// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/driver_manager.h"

#include <string.h>

#include <atomic>
#include <buffer>
#include <fixed_string>
#include <memory>
#include <minimalstdio.h>

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "devices/power_manager.h"
#include "devices/rng_proxy.h"
#include "devices/sd_card_setup.h"
#include "devices/std_streams.h"
#include "devices/usb_chip.h"
#include "devices/user_devices.h"
#include "devices/user_device_registry.h"
#include "devices/wifi_chip.h"
#include "heaps.h"
#include "services/boot_bundle.h"
#include "services/driver_file.h"
#include "services/driver_files.h"
#include "services/kept_driver_file.h"
#include "services/stats_db/kernel_statistic_ids.h"
#include "services/stats_db/stats_db.h"
#include "task/channel_graph.h"
#include "task/channel_registry.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/tasks.h"
#include "task/user_access.h"
#include "task/wait_queue.h"
#include "uapi/driver_record.h"
#include "uapi/driver_swap.h"
#include "uapi/management.h"
#include "uapi/network.h"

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

    //  A swap: for the new process to load its file, which takes as long as others keep the SD card busy, for it to get ready
    //      after that, for the old one to hand over, and for callers to be parked.  The old one serves until it hands over.

    constexpr milliseconds LOAD_LIMIT(30000);
    constexpr milliseconds STAGE_LIMIT(3000);
    constexpr milliseconds QUIESCE_LIMIT(500);
    constexpr milliseconds PARK_LIMIT(2000);

    //  Callers of a driver that starts, or exits and restarts: the reaper takes up to 2 s to release the old process.  With a
    //      restart delay of MAX_PARKED_DELAY or more they fail at once instead.

    constexpr milliseconds RESTART_PARK_LIMIT(4000);
    constexpr milliseconds MAX_PARKED_DELAY(1000);

    //  Above the default of 1, at which a task never earns the counter to preempt a busy one when its wait ends: a driver
    //      sharing a core with one would serve, or read its own file, one step per tick.

    constexpr uint32_t SERVICE_PRIORITY = 3;

    //  For a driver that calls no other: woken on the core of a busy service that calls it, it must win.  At the same priority
    //      they tie, and the driver waits for the tick.

    constexpr uint32_t DEVICE_DRIVER_PRIORITY = 4;

    //  For a program that nobody waits for.

    constexpr uint32_t CLIENT_PRIORITY = 1;

    constexpr milliseconds BUNDLE_DRIVERS_LIMIT(20000);
    constexpr milliseconds BUNDLE_DRIVERS_POLL(10);

    //  What the kernel knows of a driver before it has read its file, whose record says the rest.

    struct DriverDefinition
    {
        ExpectedDriver expected;
        const char *file;                   //  on the boot partition
        const char *bundled;                //  "bundle:<name>" for one that starts from the boot bundle, else null
        unsigned long (*argument)();        //  null: 0
        bool (*start_at_boot)();            //  null: only when asked
        void (*before_start)();             //  on the manager's task before each start, restarts and swaps included; may sleep

        minstd::string_view Name() const
        {
            return expected.name_;
        }

        bool OnTheCard() const
        {
            return bundled == nullptr;
        }

        constexpr const ChannelGrants &Channels() const
        {
            return expected.most_.channels_;
        }

        constexpr bool Serves() const
        {
            return Channels().serves_ != NO_CHANNEL_CAPABILITIES;
        }

        constexpr uint32_t Priority() const
        {
            if (!Serves())
            {
                return CLIENT_PRIORITY;
            }

            return (Channels().calls_ == NO_CHANNEL_CAPABILITIES) ? DEVICE_DRIVER_PRIORITY : SERVICE_PRIORITY;
        }
    };

    bool Always()
    {
        return true;
    }

    minstd::atomic<unsigned long> test_echo_flags{0};

    unsigned long EchoDriverCase()
    {
        return 19 | (test_echo_flags.exchange(0) << 8);
    }

    unsigned long NetworkServiceArgument()
    {
        return NETWORK_ARGUMENT_TEST_NIC | (WiFiPresent() ? NETWORK_ARGUMENT_WIFI : 0);
    }

    constexpr const char *TEST_ECHO_FILES[] = {"drivers/test_echo.drv", "drivers/test_echo_altered.drv", "drivers/hw_rng.drv",
                                               "drivers/no_such_file.drv", "drivers/test_echo_failing.drv"};

    minstd::atomic<uint32_t> test_echo_file{static_cast<uint32_t>(TestEchoFile::GENUINE)};

    constexpr ExpectedDriver Expected(minstd::string_view name, DeviceCapabilities devices, ChannelId serves,
                                      ChannelCapabilities calls = NO_CHANNEL_CAPABILITIES, uint64_t max_heap = 0)
    {
        return {.name_ = name, .most_ = {.devices_ = devices, .channels_ = {.serves_ = CapabilityFor(serves), .calls_ = calls}, .max_heap_ = max_heap}};
    }

    //  What a driver may pass on: a few pieces, and its heap's worth.

    constexpr uint64_t FEW_STATE_PIECES = 4;

    //  Room for a service to grow without a new kernel.

    constexpr uint64_t FILESYSTEM_MAX_HEAP = 16 * 1024 * 1024;
    constexpr uint64_t NETWORK_MAX_HEAP = 16 * 1024 * 1024;

    constexpr uint64_t CLI_MAX_HEAP = 8 * 1024 * 1024;

    constexpr ExpectedDriver COMMAND_LINE = {.name_ = "cli", .most_ = {.channels_ = {.calls_ = CapabilityFor(ChannelId::FILESYSTEM) | CapabilityFor(ChannelId::NETWORK)}, .max_heap_ = CLI_MAX_HEAP, .system_ = SYSTEM_RIGHTS}};

    constexpr DriverDefinition DRIVERS[] = {
        {Expected("test-echo", NO_DEVICE_CAPABILITIES, ChannelId::TEST_ECHO), TEST_ECHO_FILES[0], nullptr, EchoDriverCase, nullptr, nullptr},
        {Expected("hw-rng", CapabilityFor(UserDeviceId::HW_RNG), ChannelId::HW_RNG), "drivers/hw_rng.drv", nullptr, nullptr, HardwareRNGPresent, nullptr},
        {Expected("console", CapabilityFor(UserDeviceId::CONSOLE_UART), ChannelId::CONSOLE), "drivers/console.drv", "bundle:console", nullptr, Always, nullptr},
        {Expected("sd-card", CapabilityFor(UserDeviceId::SD_CARD), ChannelId::SD_CARD), "drivers/sd_card.drv", "bundle:sd-card", SDCardDriverArgument, Always, nullptr},
        {Expected("test-nic", NO_DEVICE_CAPABILITIES, ChannelId::TEST_NIC), "drivers/test_nic.drv", nullptr, nullptr, nullptr, nullptr},
        {Expected("wifi", CapabilityFor(UserDeviceId::WIFI_SDIO), ChannelId::WIFI), "drivers/wifi.drv", nullptr, WiFiDriverArgument, nullptr, CycleWiFiPower},
        {Expected("usb", CapabilityFor(UserDeviceId::USB), ChannelId::USB), "drivers/usb.drv", nullptr, UsbDriverArgument, UsbPresent, CycleUsbPower},
        {Expected("filesystem", NO_DEVICE_CAPABILITIES, ChannelId::FILESYSTEM, CapabilityFor(ChannelId::SD_CARD), FILESYSTEM_MAX_HEAP), "drivers/filesystem.drv", "bundle:filesystem", nullptr, Always, nullptr},
        {Expected("network", NO_DEVICE_CAPABILITIES, ChannelId::NETWORK, CapabilityFor(ChannelId::TEST_NIC) | CapabilityFor(ChannelId::WIFI), NETWORK_MAX_HEAP), "drivers/network.drv", nullptr, NetworkServiceArgument, Always, nullptr},
        {COMMAND_LINE, "drivers/cli.drv", "bundle:cli", nullptr, nullptr, nullptr},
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
                if ((driver.Channels().serves_ & CapabilityFor(static_cast<ChannelId>(id))) != 0)
                {
                    calls[id] = driver.Channels().calls_;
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
            if ((driver.Channels().calls_ & CapabilityFor(ChannelId::USB)) != 0)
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

    //  From STAGING on, the slot's other process is the new one; from ADOPTING, the old one.

    typedef enum class SwapPhase : uint32_t
    {
        NONE = 0,
        STAGING,        //  the new process has yet to call take over
        QUIESCING,      //  callers are parked, and the old one has yet to hand over
        HANDING_OVER,   //  it is giving up its devices and channels, and can't serve again
        HANDED_OVER,
        ADOPTING,       //  the new one has them, and has yet to receive
    } SwapPhase;

    struct PassedState;

    using PassedStatePointer = minstd::unique_ptr<PassedState>;

    struct PassedState
    {
        explicit PassedState(uint64_t length)
            : bytes_(__os_dynamic_heap_resource, length)
        {
        }

        minstd::heap_buffer<uint8_t> bytes_;
        PassedStatePointer next_;
    };

    //  What a driver leaves for the one that replaces it, piece by piece.  The drivers' own calls and the manager all use it,
    //      and nothing is allocated, freed or copied under its lock.

    class DriverHandover
    {
    public:
        //  For the swap that begins.  With 'drop' what is passed on is thrown away, and the driver can't tell.

        void Begin(bool drop)
        {
            Free(TakeAll(drop));
        }

        void Discard()
        {
            Begin(false);
        }

        //  A null 'piece' is none.  DRIVER_NO_SWAP unless 'allowed' still holds under the lock, so that nothing follows a Discard().

        template <typename Allowed>
        int Replace(PassedStatePointer piece, Allowed allowed)
        {
            PassedStatePointer replaced;

            {
                Guard guard(lock_);

                if (!allowed())
                {
                    return DRIVER_NO_SWAP;
                }

                pieces_ = piece ? 1 : 0;
                replaced = minstd::move(first_);
                first_ = drop_ ? PassedStatePointer() : minstd::move(piece);
            }

            Free(minstd::move(replaced));

            return DRIVER_SUCCESS;
        }

        template <typename Allowed>
        int Append(PassedStatePointer piece, uint64_t most_pieces, Allowed allowed)
        {
            Guard guard(lock_);

            if (!allowed())
            {
                return DRIVER_NO_SWAP;
            }

            if (pieces_ >= most_pieces)
            {
                return DRIVER_STATE_TOO_LONG;
            }

            pieces_++;

            if (drop_)
            {
                return DRIVER_SUCCESS;
            }

            minstd::reference_wrapper<PassedStatePointer> end(first_);

            while (end.get())
            {
                end = minstd::reference_wrapper<PassedStatePointer>(end.get()->next_);
            }

            end.get() = minstd::move(piece);

            return DRIVER_SUCCESS;
        }

        //  The first piece left, null if there is none.  One longer than 'capacity' stays.

        PassedStatePointer Take(uint64_t capacity, uint64_t &length)
        {
            Guard guard(lock_);

            length = first_ ? first_->bytes_.buffer_size() : 0;

            if ((length == 0) || (length > capacity))
            {
                return PassedStatePointer();
            }

            PassedStatePointer taken = minstd::move(first_);

            first_ = minstd::move(taken->next_);

            return taken;
        }

    private:
        class Guard
        {
        public:
            explicit Guard(SpinLock &lock)
                : lock_(lock)
            {
                lock_.Lock();
            }

            ~Guard()
            {
                lock_.Unlock();
            }

            Guard(const Guard &) = delete;
            Guard &operator=(const Guard &) = delete;

        private:
            task::KernelWaitPolicy::IRQGuard irqs_;
            SpinLock &lock_;
        };

        SpinLock lock_;
        PassedStatePointer first_;
        uint64_t pieces_ = 0;           //  passed, dropped ones too
        bool drop_ = false;

        PassedStatePointer TakeAll(bool drop)
        {
            Guard guard(lock_);

            pieces_ = 0;
            drop_ = drop;

            return minstd::move(first_);
        }

        //  One by one: a chain that frees itself needs stack for every piece.

        static void Free(PassedStatePointer first)
        {
            while (first)
            {
                PassedStatePointer next = minstd::move(first->next_);

                first = minstd::move(next);
            }
        }
    };

    //  id_ and released_ are read or written by other tasks.

    struct DriverProcess
    {
        minstd::atomic<uint32_t> id_{0};
        minstd::atomic<bool> released_{false};

        UUID task_id_;
        bool killed_ = false;
        time_point<nanoseconds> started_at_;

        uint32_t Id() const
        {
            return id_.load(minstd::memory_order_acquire);
        }

        bool Released() const
        {
            return released_.load(minstd::memory_order_acquire);
        }
    };

    //  wanted_ and the requests are written by other tasks, and phase_ and ready_ by the drivers' own calls too; the rest
    //      only by the manager task.  Status readers may see a slot mid-update, which costs them nothing worse than a
    //      stale count.

    struct DriverSlot
    {
        minstd::atomic<bool> wanted_{false};
        minstd::atomic<bool> restart_requested_{false};
        minstd::atomic<bool> swap_requested_{false};
        minstd::atomic<bool> drop_requested_{false};    //  the swap requested is to drop the driver's state
        minstd::atomic<uint32_t> state_{static_cast<uint32_t>(DriverState::STOPPED)};
        minstd::atomic<uint32_t> starts_{0};
        minstd::atomic<uint32_t> exits_{0};
        minstd::atomic<uint32_t> kills_{0};
        minstd::atomic<uint32_t> last_restart_delay_ms_{0};
        minstd::atomic<uint32_t> swaps_{0};
        minstd::atomic<uint32_t> failed_swaps_{0};
        minstd::atomic<uint32_t> rollbacks_{0};
        minstd::atomic<uint32_t> version_{0};
        minstd::string_view last_swap_failure_;     //  written before failed_swaps_ counts it

        BasicDriverFiles<KeptDriverFile> files_;
        KeptDriverFilePointer staged_file_;         //  the swap's new process's, once it has loaded it

        DriverProcess processes_[2];
        minstd::atomic<uint32_t> serving_{0};       //  the driver's process; the other is a swap's, or nothing

        milliseconds next_delay_{FIRST_RESTART_DELAY};
        time_point<nanoseconds> restart_at_;

        minstd::atomic<uint32_t> phase_{static_cast<uint32_t>(SwapPhase::NONE)};
        minstd::atomic<uint32_t> ready_{0};         //  the process waiting to take over
        minstd::atomic<uint32_t> refused_{0};       //  the last process whose file was refused
        task::WaitQueue swap_queue_;                //  it, and the one that has handed over
        time_point<nanoseconds> swap_deadline_;     //  STAGING and QUIESCING
        time_point<nanoseconds> park_deadline_;     //  while parking_
        bool parking_ = false;
        bool dropping_ = false;

        DriverHandover handover_;

        DriverState State() const
        {
            return static_cast<DriverState>(state_.load(minstd::memory_order_acquire));
        }

        void SetState(DriverState state)
        {
            state_.store(static_cast<uint32_t>(state), minstd::memory_order_release);
        }

        SwapPhase Phase() const
        {
            return static_cast<SwapPhase>(phase_.load(minstd::memory_order_acquire));
        }

        void SetPhase(SwapPhase phase)
        {
            phase_.store(static_cast<uint32_t>(phase), minstd::memory_order_release);
        }

        bool ChangePhase(SwapPhase from, SwapPhase to)
        {
            uint32_t expected = static_cast<uint32_t>(from);

            return phase_.compare_exchange_strong(expected, static_cast<uint32_t>(to), minstd::memory_order_acq_rel);
        }

        DriverProcess &Serving()
        {
            return processes_[serving_.load(minstd::memory_order_acquire)];
        }

        const DriverProcess &Serving() const
        {
            return processes_[serving_.load(minstd::memory_order_acquire)];
        }

        //  The driver has yet to show that it runs well.

        bool Unsettled() const
        {
            return (next_delay_ > FIRST_RESTART_DELAY) || files_.OnTrial();
        }

        void NoteVersion()
        {
            version_.store(files_.Bytes().le32(DRIVER_FILE_RECORD_OFFSET + offsetof(DriverRecord, version_)));
        }

        //  A driver that names no layout passes on nothing that its clients would miss.

        bool StagedFileReadsState() const
        {
            constexpr size_t LAYOUT = DRIVER_FILE_RECORD_OFFSET + offsetof(DriverRecord, state_layout_);
            const uint32_t passed = files_.Bytes().le32(LAYOUT);

            return (passed == 0) || (staged_file_->bytes().le32(LAYOUT) == passed);
        }

        DriverProcess &Other()
        {
            return processes_[1 - serving_.load(minstd::memory_order_acquire)];
        }

        void ExchangeProcesses()
        {
            serving_.store(1 - serving_.load(minstd::memory_order_relaxed), minstd::memory_order_release);
        }

        //  When the manager next has to look at the slot; false if only a ring can change it.

        bool NextWake(time_point<nanoseconds> &when) const
        {
            const SwapPhase phase = Phase();
            bool timed = false;

            const auto consider = [&timed, &when](time_point<nanoseconds> candidate)
            {
                when = (!timed || (candidate < when)) ? candidate : when;
                timed = true;
            };

            if (State() == DriverState::RESTART_PENDING)
            {
                consider(restart_at_);
            }

            if ((phase == SwapPhase::STAGING) || (phase == SwapPhase::QUIESCING))
            {
                consider(swap_deadline_);
            }

            if ((State() == DriverState::RUNNING) && Unsettled())
            {
                consider(processes_[serving_.load(minstd::memory_order_acquire)].started_at_ + STABLE_RUN);
            }

            if (parking_ && ((phase == SwapPhase::NONE) || (phase == SwapPhase::ADOPTING)))
            {
                consider(park_deadline_);
            }

            return timed;
        }
    };

    DriverSlot slots[static_cast<uint32_t>(DriverId::COUNT)];

    task::IODoorbell manager_doorbell;

    minstd::atomic<bool> boot_filesystem_served{false};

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

                    time_point<nanoseconds> slot_wake;

                    if (slots[id].NextWake(slot_wake) && (!timed || (slot_wake < next_wake)))
                    {
                        timed = true;
                        next_wake = slot_wake;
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

            if ((slot.Other().Id() != 0) && slot.Other().Released() && (slot.Phase() == SwapPhase::NONE))
            {
                slot.Other().id_.store(0, minstd::memory_order_release);
            }

            StepDriver(id, now);
            StepParking(id, now);
        }

        static void StepDriver(uint32_t id, time_point<nanoseconds> now)
        {
            DriverSlot &slot = slots[id];
            DriverProcess &process = slot.Serving();
            const DriverDefinition &driver = DRIVERS[id];
            const bool wanted = slot.wanted_.load(minstd::memory_order_acquire);
            const bool restart = slot.restart_requested_.exchange(false, minstd::memory_order_acq_rel);
            const bool swapping = (slot.Phase() != SwapPhase::NONE);

            switch (slot.State())
            {
            case DriverState::STOPPED:
            case DriverState::REFUSED:
                slot.swap_requested_.store(false, minstd::memory_order_release);

                if (wanted && (!driver.OnTheCard() || boot_filesystem_served.load(minstd::memory_order_acquire)))
                {
                    slot.next_delay_ = FIRST_RESTART_DELAY;
                    Launch(id, now);
                }
                break;

            case DriverState::RUNNING:
                if (slot.files_.Empty())
                {
                    KeepFile(slot);
                }

                if (slot.Unsettled() && (now - process.started_at_ >= STABLE_RUN))
                {
                    slot.next_delay_ = FIRST_RESTART_DELAY;
                    slot.files_.EndTrial();
                    ParkThroughRestart(id);
                }

                if (!process.Released())
                {
                    if ((!wanted || (restart && !swapping)) && !process.killed_)
                    {
                        if (swapping)
                        {
                            FailSwap(id, "the driver was stopped");
                        }

                        Kill(id, wanted);
                    }
                    else
                    {
                        StepSwap(id, now);
                    }

                    break;
                }

                if (swapping)
                {
                    const bool adopting = (slot.Phase() == SwapPhase::ADOPTING);

                    FailSwap(id, adopting ? "the new process exited as it took over" : "the driver exited");

                    if (adopting && wanted)
                    {
                        RollBack(id);
                    }
                }

                slot.exits_.fetch_add(1);

                if (!wanted)
                {
                    LogInfo("Driver '%s' (process %u) exited, and stays stopped\n", driver.Name().data(), process.Id());
                    process.id_.store(0);
                    SetDown(id, DriverState::STOPPED);
                    break;
                }

                //  Its file won't be any better in 100 ms.

                if (slot.refused_.load(minstd::memory_order_acquire) == process.Id())
                {
                    if (!driver.OnTheCard())
                    {
                        StopForWantOf(driver);
                    }

                    LogError("Driver '%s' stays down\n", driver.Name().data());
                    slot.wanted_.store(false, minstd::memory_order_release);
                    process.id_.store(0);
                    SetDown(id, DriverState::REFUSED);
                    break;
                }

                if (slot.files_.Exited())
                {
                    NoteRollBack(id);
                }

                LogError("Driver '%s' (process %u) exited: restarting in %ld ms\n", driver.Name().data(), process.Id(), slot.next_delay_.count());

                process.id_.store(0);
                ScheduleRestart(slot, now);
                break;

            case DriverState::RESTART_PENDING:
                if (!wanted)
                {
                    SetDown(id, DriverState::STOPPED);
                }
                else if (now >= slot.restart_at_)
                {
                    driver_restarts.Increment();
                    Launch(id, now);
                }
                break;
            }
        }

        static void SetDown(uint32_t id, DriverState state)
        {
            ParkCallersWhenServerExits(DRIVERS[id].Channels().serves_, milliseconds(0));

            if (DRIVERS[id].OnTheCard())
            {
                slots[id].files_.Forget();
            }

            slots[id].SetState(state);
        }

        //  The file the driver was started from, once its process has loaded it.

        static void KeepFile(DriverSlot &slot)
        {
            KeptDriverFilePointer file = TakeFile(slot.Serving());

            if (file)
            {
                slot.files_.Started(minstd::move(file));
                slot.NoteVersion();
            }
        }

        static KeptDriverFilePointer TakeFile(const DriverProcess &process)
        {
            auto task = task::GetTaskManager().FindTask(process.task_id_);

            return task.has_value() ? static_cast<task::TaskImpl &>(*task).TakeDriverFile() : KeptDriverFilePointer();
        }

        //  With the driver's process released, or never to load again.

        static void RollBack(uint32_t id)
        {
            if (slots[id].files_.RollBack())
            {
                NoteRollBack(id);
            }
        }

        static void NoteRollBack(uint32_t id)
        {
            DriverSlot &slot = slots[id];
            const uint32_t failed = slot.version_.load();

            slot.NoteVersion();
            slot.rollbacks_.fetch_add(1);
            slot.next_delay_ = FIRST_RESTART_DELAY;

            LogError("Driver '%s': version %u keeps failing, so version %u is back\n", DRIVERS[id].Name().data(), failed, slot.version_.load());
        }

        //  Without a console, an SD card or its files there is nothing to go on to.

        static void StopForWantOf(const DriverDefinition &driver)
        {
            UseEL2Console();
            printf("The system can't run without the '%s' driver: check boot_bundle.bin.  Halting.\n", driver.Name().data());
            PowerManager().Halt();
        }

        //  One step of a swap, or the start of one that was asked for.  Both processes are alive as far as the manager
        //      knows, and the driver is wanted.

        static void StepSwap(uint32_t id, time_point<nanoseconds> now)
        {
            DriverSlot &slot = slots[id];
            DriverProcess &other = slot.Other();
            const DriverDefinition &driver = DRIVERS[id];

            switch (slot.Phase())
            {
            case SwapPhase::NONE:
                if ((other.Id() != 0) || slot.Serving().killed_ || !slot.swap_requested_.exchange(false, minstd::memory_order_acq_rel))
                {
                    break;
                }

                //  Before the fork: the new process may ask to take over at once.

                slot.ready_.store(0, minstd::memory_order_release);
                slot.swap_deadline_ = now + LOAD_LIMIT;
                slot.dropping_ = slot.drop_requested_.load(minstd::memory_order_acquire);
                slot.handover_.Begin(slot.dropping_);
                slot.SetPhase(SwapPhase::STAGING);

                if (!Fork(id, other, now, driver.file, {}))
                {
                    FailSwap(id, "the new process could not be started");
                }
                break;

            case SwapPhase::STAGING:
                if (!slot.staged_file_)
                {
                    slot.staged_file_ = TakeFile(other);

                    if (slot.staged_file_)
                    {
                        slot.swap_deadline_ = now + STAGE_LIMIT;
                    }
                }

                if (other.Released() || (now >= slot.swap_deadline_))
                {
                    FailSwap(id, (slot.refused_.load(minstd::memory_order_acquire) == other.Id()) ? "its file is missing or refused"
                                                                                                  : "the new process was not ready to take over");
                }
                else if (slot.ready_.load(minstd::memory_order_acquire) == other.Id())
                {
                    if (!slot.staged_file_)
                    {
                        FailSwap(id, "the new process's file could not be kept");
                        break;
                    }

                    if (!slot.dropping_ && !slot.StagedFileReadsState())
                    {
                        FailSwap(id, "the new version can't read the running one's state");
                        break;
                    }

                    slot.swap_deadline_ = now + QUIESCE_LIMIT;
                    slot.park_deadline_ = now + PARK_LIMIT;
                    slot.parking_ = true;
                    slot.SetPhase(SwapPhase::QUIESCING);
                    CloseChannelAdmission(driver.Channels().serves_, PARK_LIMIT);

                    //  A server's receive tells it.

                    if (!driver.Serves())
                    {
                        RaiseProcessEvents(slot.Serving().task_id_, EVENT_HAND_OVER);
                    }
                }
                break;

            case SwapPhase::QUIESCING:
                if ((other.Released() || (now >= slot.swap_deadline_)) && slot.ChangePhase(SwapPhase::QUIESCING, SwapPhase::NONE))
                {
                    OpenChannelAdmission(driver.Channels().serves_);
                    FailSwap(id, other.Released() ? "the new process exited" : "the driver did not hand over in time");
                }
                break;

            case SwapPhase::HANDING_OVER:
                break;

            case SwapPhase::HANDED_OVER:
                if ((driver.before_start != nullptr) && !other.Released())
                {
                    NotifyChannelsReset(driver.Channels().serves_);
                    driver.before_start();
                }

                if (other.Released() || !ReassignUserDevices(driver.expected.most_.devices_, slot.Serving().Id(), other.Id()) ||
                    !RebindChannels(driver.Channels().serves_, slot.Serving().Id(), other.Id()))
                {
                    FailSwap(id, "the new process could not be given its devices and channels");
                    Kill(id, true);
                    break;
                }

                if (slot.files_.Empty())
                {
                    KeepFile(slot);
                }

                slot.files_.Adopt(minstd::move(slot.staged_file_));
                slot.NoteVersion();

                slot.SetPhase(SwapPhase::ADOPTING);
                slot.ExchangeProcesses();
                slot.swap_queue_.WakeAll();
                Discard(slot.Other());
                break;

            case SwapPhase::ADOPTING:
                if (!ChannelAdmissionClosed(driver.Channels().serves_))
                {
                    LogInfo("Driver '%s' swapped: process %u took over from %u\n", driver.Name().data(), slot.Serving().Id(), other.Id());
                    slot.SetPhase(SwapPhase::NONE);
                    slot.handover_.Discard();
                    slot.swaps_.fetch_add(1);
                }
                else if (now >= slot.park_deadline_)
                {
                    FailSwap(id, "the new process did not begin serving in time");
                    Kill(id, true);
                    RollBack(id);
                }
                break;
            }
        }

        //  Callers wait for the driver that serves next, but no longer than their limit, nor for one that isn't coming.

        static void StepParking(uint32_t id, time_point<nanoseconds> now)
        {
            DriverSlot &slot = slots[id];
            const ChannelCapabilities channels = DRIVERS[id].Channels().serves_;

            if (slot.Phase() != SwapPhase::NONE)
            {
                return;
            }

            if (!ChannelAdmissionClosed(channels))
            {
                slot.parking_ = false;
                return;
            }

            //  An exit, or StartDriver(), closes admission without the manager.

            if (!slot.parking_)
            {
                slot.parking_ = true;
                slot.park_deadline_ = now + RESTART_PARK_LIMIT;
            }

            const DriverState state = slot.State();
            const bool down = ((state == DriverState::STOPPED) || (state == DriverState::REFUSED)) && !slot.wanted_.load(minstd::memory_order_acquire);
            const bool restarts_too_late = (state == DriverState::RESTART_PENDING) && (slot.restart_at_ >= slot.park_deadline_);

            if ((now >= slot.park_deadline_) || down || restarts_too_late)
            {
                OpenChannelAdmission(channels);
                slot.parking_ = false;
            }
        }

        //  Callers wait through the driver's next exit if it will be restarted soon enough.

        static void ParkThroughRestart(uint32_t id)
        {
            ParkCallersWhenServerExits(DRIVERS[id].Channels().serves_, (slots[id].next_delay_ < MAX_PARKED_DELAY) ? RESTART_PARK_LIMIT : milliseconds(0));
        }

        //  Discards the swap's other process.  Admission stays as it is.

        static void FailSwap(uint32_t id, const char *reason)
        {
            DriverSlot &slot = slots[id];

            LogWarning("Driver '%s' not swapped: %s\n", DRIVERS[id].Name().data(), reason);

            //  Killed before the phase changes, or it might find there is no swap and open the driver's channel.

            Discard(slot.Other());
            slot.staged_file_ = KeptDriverFilePointer();
            slot.last_swap_failure_ = minstd::string_view(reason);
            slot.SetPhase(SwapPhase::NONE);
            slot.handover_.Discard();
            slot.failed_swaps_.fetch_add(1);
        }

        //  One that can't be killed has exited, perhaps before its id was recorded for the reaper's notice.

        static void Discard(DriverProcess &process)
        {
            if (!KillProcess(process))
            {
                process.released_.store(true, minstd::memory_order_release);
            }
        }

        static bool KillProcess(DriverProcess &process)
        {
            if ((process.Id() == 0) || process.killed_ || process.Released())
            {
                return true;
            }

            process.killed_ = true;

            return task::GetTaskManager().KillTask(process.task_id_);
        }

        //  The process may finish an uninterruptible wait first, so this only starts it going: the reaper's release
        //      still marks the exit.

        static void Kill(uint32_t id, bool restarting)
        {
            DriverSlot &slot = slots[id];
            DriverProcess &process = slot.Serving();

            if (restarting)
            {
                NotifyChannelServerExiting(process.Id());
                LogWarning("Driver '%s' (process %u) killed to restart it\n", DRIVERS[id].Name().data(), process.Id());
            }
            else
            {
                ParkCallersWhenServerExits(DRIVERS[id].Channels().serves_, milliseconds(0));
                LogInfo("Driver '%s' (process %u) killed to stop it\n", DRIVERS[id].Name().data(), process.Id());
            }

            slot.kills_.fetch_add(1);

            if (!KillProcess(process))
            {
                LogError("Driver '%s' (process %u) could not be killed\n", DRIVERS[id].Name().data(), process.Id());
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

            ParkThroughRestart(id);
            CloseChannelAdmissionUntilServed(DRIVERS[id].Channels().serves_, RESTART_PARK_LIMIT);

            if (DRIVERS[id].before_start != nullptr)
            {
                DRIVERS[id].before_start();
            }

            const DriverDefinition &driver = DRIVERS[id];

            if (!Fork(id, slot.Serving(), now, driver.OnTheCard() ? driver.file : driver.bundled, slot.files_.Bytes()))
            {
                LogError("Driver '%s' could not be started: retrying in %ld ms\n", DRIVERS[id].Name().data(), slot.next_delay_.count());
                ScheduleRestart(slot, now);
                return;
            }

            slot.SetState(DriverState::RUNNING);
        }

        //  From 'kept', or if that is empty from the file 'path' names.

        static bool Fork(uint32_t id, DriverProcess &process, time_point<nanoseconds> now, const char *path, minstd::byte_view kept)
        {
            const DriverDefinition &driver = DRIVERS[id];

            const uint32_t test_file = ((id == static_cast<uint32_t>(DriverId::TEST_ECHO)) && kept.empty()) ? test_echo_file.exchange(0) : 0;

            minstd::fixed_string<MAX_FILENAME_LENGTH> file((test_file != 0) ? TEST_ECHO_FILES[test_file] : path);

            process.released_.store(false, minstd::memory_order_release);

            const unsigned long argument = (driver.argument != nullptr) ? driver.argument() : 0;

            auto forked = task::GetTaskManager().ForkDriverTask(file, argument, task::TaskDefinition{driver.Name().data(), driver.Priority()}, driver.expected, kept);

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
                return false;
            }

            driver_starts.Increment();
            slots[id].starts_.fetch_add(1);

            process.task_id_ = forked.Value();
            process.killed_ = false;
            process.started_at_ = now;
            process.id_.store(process_id, minstd::memory_order_release);

            //  One refused at once may be gone already: the reaper drops a task before its notice, which found no id here.

            if (!task::GetTaskManager().FindTask(forked.Value()).has_value())
            {
                process.released_.store(true, minstd::memory_order_release);
            }

            return true;
        }
    };

    DriverManagerTask manager_task;

    bool Serving(const DriverDefinition &driver)
    {
        for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
        {
            const ChannelId channel = static_cast<ChannelId>(id);

            if (((driver.Channels().serves_ & CapabilityFor(channel)) != 0) && (GetChannel(channel).Server() == 0))
            {
                return false;
            }
        }

        return true;
    }

    //  The slot of the driver 'task' runs.

    minstd::optional<minstd::reference_wrapper<DriverSlot>> SlotOf(const task::TaskImpl &task)
    {
        for (uint32_t id = 0; id < static_cast<uint32_t>(DriverId::COUNT); id++)
        {
            if (task.Runs(DRIVERS[id].expected))
            {
                return minstd::reference_wrapper<DriverSlot>(slots[id]);
            }
        }

        return minstd::nullopt;
    }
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

        //  After 'wanted_', or the manager could let the callers go for a driver that isn't coming.

        CloseChannelAdmissionUntilServed(DRIVERS[static_cast<uint32_t>(id)].Channels().serves_, RESTART_PARK_LIMIT);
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

void RestartServer(ChannelId channel)
{
    for (uint32_t id = 0; id < static_cast<uint32_t>(DriverId::COUNT); id++)
    {
        if ((DRIVERS[id].Channels().serves_ & CapabilityFor(channel)) != 0)
        {
            RestartDriver(static_cast<DriverId>(id));
        }
    }
}

bool SwapDriver(DriverId id, SwapState state)
{
    if ((id >= DriverId::COUNT) || (slots[static_cast<uint32_t>(id)].State() != DriverState::RUNNING))
    {
        return false;
    }

    slots[static_cast<uint32_t>(id)].drop_requested_.store(state == SwapState::DROP, minstd::memory_order_release);
    slots[static_cast<uint32_t>(id)].swap_requested_.store(true, minstd::memory_order_release);
    manager_doorbell.Ring();

    return true;
}

minstd::optional<DriverId> FindDriver(minstd::string_view name)
{
    for (uint32_t id = 0; id < static_cast<uint32_t>(DriverId::COUNT); id++)
    {
        if (DRIVERS[id].Name() == name)
        {
            return static_cast<DriverId>(id);
        }
    }

    return minstd::nullopt;
}

void SetTestEchoFlags(unsigned long flags)
{
    test_echo_flags.store(flags);
}

void SetTestEchoFile(TestEchoFile file)
{
    test_echo_file.store(static_cast<uint32_t>(file));
}

DriverStatus GetDriverStatus(DriverId id)
{
    if (id >= DriverId::COUNT)
    {
        return DriverStatus{"", DriverState::STOPPED, 0, 0, 0, 0, 0, 0, 0, 0, 0, {}};
    }

    const DriverSlot &slot = slots[static_cast<uint32_t>(id)];

    return DriverStatus{DRIVERS[static_cast<uint32_t>(id)].Name().data(), slot.State(), slot.Serving().Id(), slot.starts_.load(),
                        slot.exits_.load(), slot.kills_.load(), slot.last_restart_delay_ms_.load(), slot.swaps_.load(), slot.failed_swaps_.load(),
                        slot.rollbacks_.load(), slot.version_.load(), slot.last_swap_failure_};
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
    case DriverState::REFUSED:
        return "refused";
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
        for (DriverProcess &process : slot.processes_)
        {
            if (process.Id() == process_id)
            {
                process.released_.store(true, minstd::memory_order_release);
                manager_doorbell.Ring();
            }
        }
    }
}

void NotifyDriverRefused(const task::TaskImpl &task)
{
    const auto found = SlotOf(task);

    if (found.has_value())
    {
        found->get().refused_.store(task.ProcessId(), minstd::memory_order_release);
    }
}

void NotifyDriverLoaded()
{
    manager_doorbell.Ring();
}

bool AwaitBundleDrivers()
{
    milliseconds waited(0);

    for (const DriverDefinition &driver : DRIVERS)
    {
        while (!driver.OnTheCard() && !Serving(driver))
        {
            if (waited >= BUNDLE_DRIVERS_LIMIT)
            {
                return false;
            }

            task::TaskImpl::GetTask().SleepFor(duration_cast<minstd::chrono::microseconds>(BUNDLE_DRIVERS_POLL));
            waited += BUNDLE_DRIVERS_POLL;
        }
    }

    return true;
}

void NotifyBootFilesystemServed()
{
    boot_filesystem_served.store(true, minstd::memory_order_release);
    manager_doorbell.Ring();
}

void NotifyDriverServing()
{
    manager_doorbell.Ring();
}

int TakeOverDriver(task::TaskImpl &task)
{
    const auto found = SlotOf(task);

    if (!found.has_value())
    {
        return DRIVER_SUCCESS;
    }

    DriverSlot &slot = found->get();
    const uint32_t process_id = task.ProcessId();

    if ((slot.Phase() == SwapPhase::NONE) || (slot.Serving().Id() == process_id))
    {
        return DRIVER_SUCCESS;
    }

    if (!PrepareUserDevices(task) || !PrepareChannels(task))
    {
        return DRIVER_NO_MEMORY;
    }

    slot.ready_.store(process_id, minstd::memory_order_release);
    manager_doorbell.Ring();

    //  A swap called off ends this with a kill.

    slot.swap_queue_.Wait([&slot, process_id]() { return slot.Serving().Id() == process_id; }, task::WaitReason::CHANNEL);

    return (slot.Serving().Id() == process_id) ? DRIVER_SUCCESS : DRIVER_INTERRUPTED;
}

//  The process unmaps its own memory, so the manager never edits page tables the reaper may be freeing.  It then stays
//      in the kernel until it is killed.

int HandOverDriver(task::TaskImpl &task)
{
    const auto found = SlotOf(task);

    if (!found.has_value() || (found->get().Serving().Id() != task.ProcessId()) || (found->get().Phase() != SwapPhase::QUIESCING))
    {
        return DRIVER_NO_SWAP;
    }

    DriverSlot &slot = found->get();

    switch (AwaitIdleChannels(task))
    {
    case CHANNEL_SUCCESS:
        break;

    case CHANNEL_REPLY_PENDING:
        return DRIVER_REPLY_PENDING;

    case CHANNEL_INTERRUPTED:
        return DRIVER_INTERRUPTED;

    default:
        return DRIVER_NO_SWAP;
    }

    if (!slot.ChangePhase(SwapPhase::QUIESCING, SwapPhase::HANDING_OVER))
    {
        return DRIVER_NO_SWAP;
    }

    SurrenderUserDevices(task);
    SurrenderChannels(task);

    //  Fails if the driver was stopped meanwhile: then it is being killed.

    slot.ChangePhase(SwapPhase::HANDING_OVER, SwapPhase::HANDED_OVER);
    manager_doorbell.Ring();

    slot.swap_queue_.Wait([]() { return false; }, task::WaitReason::CHANNEL);

    return DRIVER_INTERRUPTED;
}

int PassDriverState(task::TaskImpl &task, uint64_t state, uint64_t length, bool append)
{
    if (length > DRIVER_STATE_MAX)
    {
        return DRIVER_STATE_TOO_LONG;
    }

    const auto found = SlotOf(task);

    if (!found.has_value())
    {
        return DRIVER_NO_SWAP;
    }

    DriverSlot &slot = found->get();

    const auto quiescing = [&slot, &task]()
    {
        return (slot.Serving().Id() == task.ProcessId()) && (slot.Phase() == SwapPhase::QUIESCING);
    };

    if (!quiescing())
    {
        return DRIVER_NO_SWAP;
    }

    PassedStatePointer passed;

    if (length > 0)
    {
        passed = dynamic_new<PassedState>(length);

        if (!passed || (passed->bytes_.buffer_size() != length))
        {
            return DRIVER_NO_MEMORY;
        }

        if (!task::CopyToKernelSpaceFromUserSpace(passed->bytes_.data(), state, length))
        {
            return DRIVER_BAD_ADDRESS;
        }
    }

    if (!append)
    {
        return slot.handover_.Replace(minstd::move(passed), quiescing);
    }

    return passed ? slot.handover_.Append(minstd::move(passed), FEW_STATE_PIECES + (task.MaxUserHeap() / DRIVER_STATE_MAX), quiescing) : DRIVER_SUCCESS;
}

int TakeDriverState(task::TaskImpl &task, uint64_t state, uint64_t capacity, uint64_t &length)
{
    length = 0;

    const auto found = SlotOf(task);

    if (!found.has_value() || (found->get().Serving().Id() != task.ProcessId()) || (found->get().Phase() != SwapPhase::ADOPTING))
    {
        return DRIVER_SUCCESS;
    }

    const PassedStatePointer passed = found->get().handover_.Take(capacity, length);

    if (!passed)
    {
        return (length == 0) ? DRIVER_SUCCESS : DRIVER_STATE_TOO_LONG;
    }

    return task::CopyToUserSpaceFromKernelSpace(state, passed->bytes_.data(), length) ? DRIVER_SUCCESS : DRIVER_BAD_ADDRESS;
}
