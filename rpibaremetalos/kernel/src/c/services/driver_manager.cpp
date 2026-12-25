// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/driver_manager.h"

#include <atomic>
#include <fixed_string>

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "devices/rng_proxy.h"
#include "devices/sd_card_proxy.h"
#include "devices/usb_chip.h"
#include "devices/user_device_registry.h"
#include "devices/wifi_chip.h"
#include "services/stats_db/kernel_statistic_ids.h"
#include "services/stats_db/stats_db.h"
#include "task/channel_graph.h"
#include "task/channel_registry.h"
#include "task/io_doorbell.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/tasks.h"

namespace
{
    using minstd::chrono::duration_cast;
    using minstd::chrono::milliseconds;
    using minstd::chrono::nanoseconds;
    using minstd::chrono::time_point;

    constexpr milliseconds FIRST_RESTART_DELAY(100);
    constexpr milliseconds MAX_RESTART_DELAY(10000);

    //  A driver that ran this long before exiting starts again from FIRST_RESTART_DELAY.

    constexpr milliseconds STABLE_RUN(30000);

    struct DriverDefinition
    {
        const char *name;
        const char *image;                  //  a loader path: "embedded:<name>" for an image in the kernel
        unsigned long (*argument)();        //  null: 0
        DeviceCapabilities devices;
        ChannelGrants channels;
        bool (*start_at_boot)();            //  null: only when asked
        void (*before_start)();             //  on the manager's task before each start, restarts included; may sleep
    };

    bool Always()
    {
        return true;
    }

    unsigned long EchoDriverCase()
    {
        return 19;
    }

    constexpr DriverDefinition DRIVERS[] = {
        {"test-echo", "embedded:hello.bin", EchoDriverCase, NO_DEVICE_CAPABILITIES, {.serves_ = CapabilityFor(ChannelId::TEST_ECHO)}, nullptr, nullptr},
        {"hw-rng", "embedded:hw_rng_driver.bin", nullptr, CapabilityFor(UserDeviceId::HW_RNG), {.serves_ = CapabilityFor(ChannelId::HW_RNG)}, HardwareRNGPresent, nullptr},
        {"console", "embedded:console_driver.bin", nullptr, CapabilityFor(UserDeviceId::CONSOLE_UART), {.serves_ = CapabilityFor(ChannelId::CONSOLE)}, Always, nullptr},
        {"sd-card", "embedded:sd_card_driver.bin", SDCardDriverArgument, CapabilityFor(UserDeviceId::SD_CARD), {.serves_ = CapabilityFor(ChannelId::SD_CARD)}, Always, nullptr},
        {"test-nic", "embedded:test_nic_driver.bin", nullptr, NO_DEVICE_CAPABILITIES, {.serves_ = CapabilityFor(ChannelId::TEST_NIC)}, nullptr, nullptr},
        {"wifi", "embedded:wifi_driver.bin", WiFiDriverArgument, CapabilityFor(UserDeviceId::WIFI_SDIO), {.serves_ = CapabilityFor(ChannelId::WIFI)}, nullptr, CycleWiFiPower},
        {"usb", "embedded:usb_driver.bin", UsbDriverArgument, CapabilityFor(UserDeviceId::USB), {.serves_ = CapabilityFor(ChannelId::USB)}, UsbPresent, CycleUsbPower},
    };

    static_assert(sizeof(DRIVERS) / sizeof(DRIVERS[0]) == static_cast<uint32_t>(DriverId::COUNT), "a definition per driver");

    //  The kernel refuses a cycle when a driver opens its channel; this finds one here at build time.

    constexpr bool DriversFormACycle()
    {
        ChannelCallGraph calls = {};

        for (const DriverDefinition &driver : DRIVERS)
        {
            for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
            {
                if ((driver.channels.serves_ & CapabilityFor(static_cast<ChannelId>(id))) != 0)
                {
                    calls[id] = driver.channels.calls_;
                }
            }
        }

        for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
        {
            if (WouldFormCycle(calls, static_cast<ChannelId>(id), calls[id]))
            {
                return true;
            }
        }

        return false;
    }

    static_assert(!DriversFormACycle(), "no driver may call itself, through others or not");

    //  The kernel copies a client's data through its cacheable view, and the USB driver's view is non-cacheable.

    constexpr bool ADriverCallsUsb()
    {
        for (const DriverDefinition &driver : DRIVERS)
        {
            if ((driver.channels.calls_ & CapabilityFor(ChannelId::USB)) != 0)
            {
                return true;
            }
        }

        return false;
    }

    static_assert(!ADriverCallsUsb(), "the USB channel takes only the kernel's calls");

    system_stats::KernelCounterStatistic<system_stats::KernelStatisticId::DRIVER_STARTS>
        driver_starts("drivers", "starts", "EL0 driver processes started, restarts included", 0);

    system_stats::KernelCounterStatistic<system_stats::KernelStatisticId::DRIVER_RESTARTS>
        driver_restarts("drivers", "restarts", "EL0 driver processes started again after exiting", 0);

    //  wanted_, restart_requested_ and released_ are written by other tasks; the rest only by the manager task.  Status
    //      readers may see a slot mid-update, which costs them nothing worse than a stale count.

    struct DriverSlot
    {
        minstd::atomic<bool> wanted_{false};
        minstd::atomic<bool> restart_requested_{false};
        minstd::atomic<bool> released_{false};
        minstd::atomic<uint32_t> process_id_{0};
        minstd::atomic<uint32_t> state_{static_cast<uint32_t>(DriverState::STOPPED)};
        minstd::atomic<uint32_t> starts_{0};
        minstd::atomic<uint32_t> exits_{0};
        minstd::atomic<uint32_t> kills_{0};
        minstd::atomic<uint32_t> last_restart_delay_ms_{0};

        UUID task_id_;
        bool killed_ = false;               //  this process
        milliseconds next_delay_{FIRST_RESTART_DELAY};
        time_point<nanoseconds> started_at_;
        time_point<nanoseconds> restart_at_;

        DriverState State() const
        {
            return static_cast<DriverState>(state_.load(minstd::memory_order_acquire));
        }

        void SetState(DriverState state)
        {
            state_.store(static_cast<uint32_t>(state), minstd::memory_order_release);
        }
    };

    DriverSlot slots[static_cast<uint32_t>(DriverId::COUNT)];

    task::IODoorbell manager_doorbell;

    class DriverManagerTask : public Runnable
    {
    public:
        void Run() override
        {
            for (uint32_t id = 0; id < static_cast<uint32_t>(DriverId::COUNT); id++)
            {
                if ((DRIVERS[id].start_at_boot != nullptr) && DRIVERS[id].start_at_boot())
                {
                    slots[id].wanted_.store(true, minstd::memory_order_release);
                }
            }

            for (;;)
            {
                const auto now = PhysicalTimer::Now();
                bool timed = false;
                time_point<nanoseconds> next_wake;

                for (uint32_t id = 0; id < static_cast<uint32_t>(DriverId::COUNT); id++)
                {
                    Step(id, now);

                    if ((slots[id].State() == DriverState::RESTART_PENDING) && (!timed || (slots[id].restart_at_ < next_wake)))
                    {
                        timed = true;
                        next_wake = slots[id].restart_at_;
                    }
                }

                if (!timed)
                {
                    manager_doorbell.Wait(task::WaitReason::EVENT);
                    continue;
                }

                const auto remaining = next_wake - PhysicalTimer::Now();

                if (remaining.count() > 0)
                {
                    manager_doorbell.Wait(task::WaitReason::EVENT, duration_cast<minstd::chrono::microseconds>(remaining) + minstd::chrono::microseconds(1));
                }
            }
        }

    private:
        static void Step(uint32_t id, time_point<nanoseconds> now)
        {
            DriverSlot &slot = slots[id];
            const DriverDefinition &driver = DRIVERS[id];
            const bool wanted = slot.wanted_.load(minstd::memory_order_acquire);
            const bool restart = slot.restart_requested_.exchange(false, minstd::memory_order_acq_rel);

            switch (slot.State())
            {
            case DriverState::STOPPED:
                if (wanted)
                {
                    slot.next_delay_ = FIRST_RESTART_DELAY;
                    Launch(id, now);
                }
                break;

            case DriverState::RUNNING:
                if (!slot.released_.load(minstd::memory_order_acquire))
                {
                    if ((!wanted || restart) && !slot.killed_)
                    {
                        Kill(id, wanted);
                    }

                    break;
                }

                slot.exits_.fetch_add(1);

                if (!wanted)
                {
                    LogInfo("Driver '%s' (process %u) exited, and stays stopped\n", driver.name, slot.process_id_.load());
                    slot.process_id_.store(0);
                    slot.SetState(DriverState::STOPPED);
                    break;
                }

                if (duration_cast<milliseconds>(now - slot.started_at_) >= STABLE_RUN)
                {
                    slot.next_delay_ = FIRST_RESTART_DELAY;
                }

                LogError("Driver '%s' (process %u) exited: restarting in %ld ms\n", driver.name, slot.process_id_.load(), slot.next_delay_.count());

                slot.process_id_.store(0);
                ScheduleRestart(slot, now);
                break;

            case DriverState::RESTART_PENDING:
                if (!wanted)
                {
                    slot.SetState(DriverState::STOPPED);
                }
                else if (now >= slot.restart_at_)
                {
                    driver_restarts.Increment();
                    Launch(id, now);
                }
                break;
            }
        }

        //  The process may finish an uninterruptible wait first, so this only starts it going: the reaper's release
        //      still marks the exit.

        static void Kill(uint32_t id, bool restarting)
        {
            DriverSlot &slot = slots[id];

            if (restarting)
            {
                LogWarning("Driver '%s' (process %u) killed to restart it\n", DRIVERS[id].name, slot.process_id_.load());
            }
            else
            {
                LogInfo("Driver '%s' (process %u) killed to stop it\n", DRIVERS[id].name, slot.process_id_.load());
            }

            slot.killed_ = true;
            slot.kills_.fetch_add(1);

            if (!task::GetTaskManager().KillTask(slot.task_id_))
            {
                LogError("Driver '%s' (process %u) could not be killed\n", DRIVERS[id].name, slot.process_id_.load());
            }
        }

        static void ScheduleRestart(DriverSlot &slot, time_point<nanoseconds> now)
        {
            slot.restart_at_ = now + slot.next_delay_;
            slot.last_restart_delay_ms_.store(static_cast<uint32_t>(slot.next_delay_.count()));
            slot.next_delay_ = (slot.next_delay_ * 2 < MAX_RESTART_DELAY) ? slot.next_delay_ * 2 : MAX_RESTART_DELAY;
            slot.SetState(DriverState::RESTART_PENDING);
        }

        static void Launch(uint32_t id, time_point<nanoseconds> now)
        {
            DriverSlot &slot = slots[id];
            const DriverDefinition &driver = DRIVERS[id];

            minstd::fixed_string<MAX_FILENAME_LENGTH> image(driver.image);

            slot.released_.store(false, minstd::memory_order_release);

            if (driver.before_start != nullptr)
            {
                driver.before_start();
            }

            const unsigned long argument = (driver.argument != nullptr) ? driver.argument() : 0;

            auto forked = task::GetTaskManager().ForkServiceTask(image, argument, task::TaskDefinition{driver.name}, driver.devices, driver.channels);

            uint32_t process_id = 0;

            if (forked.Successful())
            {
                auto task = task::GetTaskManager().FindTask(forked.Value());

                if (task.has_value())
                {
                    process_id = static_cast<task::TaskImpl &>(*task).ProcessId();
                }
            }

            if (process_id == 0)
            {
                LogError("Driver '%s' could not be started: retrying in %ld ms\n", driver.name, slot.next_delay_.count());
                ScheduleRestart(slot, now);
                return;
            }

            driver_starts.Increment();

            slot.task_id_ = forked.Value();
            slot.killed_ = false;
            slot.started_at_ = now;
            slot.starts_.fetch_add(1);
            slot.process_id_.store(process_id, minstd::memory_order_release);
            slot.SetState(DriverState::RUNNING);
        }
    };

    DriverManagerTask manager_task;
}

bool StartDriverManager()
{
    auto forked = task::GetTaskManager().ForkKernelTask(&manager_task, task::TaskDefinition{"driver manager"});

    if (forked.Failed())
    {
        LogError("The driver manager could not be started\n");
        return false;
    }

    return true;
}

void StartDriver(DriverId id)
{
    if (id < DriverId::COUNT)
    {
        slots[static_cast<uint32_t>(id)].wanted_.store(true, minstd::memory_order_release);
        manager_doorbell.Ring();
    }
}

void StopDriver(DriverId id)
{
    if (id < DriverId::COUNT)
    {
        slots[static_cast<uint32_t>(id)].wanted_.store(false, minstd::memory_order_release);
        manager_doorbell.Ring();
    }
}

void RestartDriver(DriverId id)
{
    if (id < DriverId::COUNT)
    {
        slots[static_cast<uint32_t>(id)].restart_requested_.store(true, minstd::memory_order_release);
        manager_doorbell.Ring();
    }
}

DriverStatus GetDriverStatus(DriverId id)
{
    if (id >= DriverId::COUNT)
    {
        return DriverStatus{"", DriverState::STOPPED, 0, 0, 0, 0, 0};
    }

    const DriverSlot &slot = slots[static_cast<uint32_t>(id)];

    return DriverStatus{DRIVERS[static_cast<uint32_t>(id)].name, slot.State(), slot.process_id_.load(), slot.starts_.load(),
                        slot.exits_.load(), slot.kills_.load(), slot.last_restart_delay_ms_.load()};
}

const char *ToString(DriverState state)
{
    switch (state)
    {
    case DriverState::STOPPED:
        return "stopped";
    case DriverState::RUNNING:
        return "running";
    case DriverState::RESTART_PENDING:
        return "restart pending";
    default:
        return "unknown";
    }
}

void NotifyProcessReleased(uint32_t process_id)
{
    if (process_id == 0)
    {
        return;
    }

    for (DriverSlot &slot : slots)
    {
        if (slot.process_id_.load(minstd::memory_order_acquire) == process_id)
        {
            slot.released_.store(true, minstd::memory_order_release);
            manager_doorbell.Ring();
        }
    }
}
