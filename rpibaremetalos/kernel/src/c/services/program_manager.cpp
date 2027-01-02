// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/program_manager.h"

#include <string.h>

#include <atomic>
#include <fixed_string>
#include <functional>
#include <memory>
#include <minimalstdio.h>

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "devices/power_manager.h"
#include "devices/std_streams.h"
#include "devices/user_devices.h"
#include "devices/user_device_registry.h"
#include "devices/wifi_chip.h"
#include "heaps.h"
#include "platform/page_buffer.h"
#include "services/boot_bundle.h"
#include "services/kept_program_file.h"
#include "services/program_file.h"
#include "services/program_files.h"
#include "services/stats_db/kernel_statistic_ids.h"
#include "services/stats_db/stats_db.h"
#include "services/system_program.h"
#include "task/append_only_list.h"
#include "task/channel_graph.h"
#include "task/channel_registry.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/mutex.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/tasks.h"
#include "task/user_access.h"
#include "task/wait_queue.h"
#include "uapi/program_record.h"
#include "uapi/program_swap.h"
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

    //  A program that ran this long before exiting starts again from FIRST_RESTART_DELAY.

    constexpr milliseconds STABLE_RUN(30000);

    //  A swap: for the new process to load its file, which takes as long as others keep the SD card busy, for it to get ready
    //      after that, for the old one to hand over, and for callers to be parked.  The old one serves until it hands over.

    constexpr milliseconds LOAD_LIMIT(30000);
    constexpr milliseconds STAGE_LIMIT(3000);
    constexpr milliseconds QUIESCE_LIMIT(500);
    constexpr milliseconds PARK_LIMIT(2000);

    //  Callers of a program that starts, or exits and restarts: the reaper takes up to 2 s to release the old process.  With a
    //      restart delay of MAX_PARKED_DELAY or more they fail at once instead.

    constexpr milliseconds RESTART_PARK_LIMIT(4000);
    constexpr milliseconds MAX_PARKED_DELAY(1000);

    constexpr milliseconds BUNDLE_PROGRAMS_LIMIT(20000);
    constexpr milliseconds BUNDLE_PROGRAMS_POLL(10);

#ifdef WITH_TESTS
    constexpr unsigned long TEST_NIC_ARGUMENT = NETWORK_ARGUMENT_TEST_NIC;
#else
    constexpr unsigned long TEST_NIC_ARGUMENT = 0;
#endif

    unsigned long NetworkServiceArgument()
    {
        return TEST_NIC_ARGUMENT | (WiFiPresent() ? NETWORK_ARGUMENT_WIFI : 0);
    }

    //  What a program may pass on: a few pieces, and its heap's worth.

    constexpr uint64_t FEW_STATE_PIECES = 4;

    //  Room for a service to grow without a new kernel.

    constexpr uint64_t FILESYSTEM_MAX_HEAP = 16 * 1024 * 1024;
    constexpr uint64_t NETWORK_MAX_HEAP = 16 * 1024 * 1024;

    constexpr uint64_t CLI_MAX_HEAP = 8 * 1024 * 1024;

    constexpr ChannelSet CLI_CALLS = {ChannelId::FILESYSTEM, ChannelId::NETWORK, ChannelId::USB};
    constexpr SystemGroups CLI_SYSTEM = MANAGEMENT_GROUPS | SystemGroups(SystemGroup::INSPECT, SystemGroup::CONSOLE_INPUT);

    //  The system's own.  Their names, channels and devices are theirs alone.

    constexpr DeviceDriver HW_RNG({.name_ = "hw-rng", .file_ = "drivers/hw_rng.drv", .at_boot_ = true}, UserDeviceId::HW_RNG, ChannelId::HW_RNG);

    constexpr DeviceDriver CONSOLE({.name_ = "console", .file_ = "drivers/console.drv", .bundled_ = "bundle:console", .at_boot_ = true},
                                   UserDeviceId::CONSOLE_UART, ChannelId::CONSOLE);

    constexpr DeviceDriver VIDEO({.name_ = "video", .file_ = "drivers/video.drv", .bundled_ = "bundle:video", .at_boot_ = true, .optional_ = true, .background_ = true},
                                 UserDeviceId::FRAMEBUFFER, ChannelId::VIDEO);

    constexpr DeviceDriver SD_CARD({.name_ = "sd-card", .file_ = "drivers/sd_card.drv", .bundled_ = "bundle:sd-card", .at_boot_ = true},
                                   UserDeviceId::SD_CARD, ChannelId::SD_CARD);

    constexpr DeviceDriver WIFI({.name_ = "wifi", .file_ = "drivers/wifi.drv"}, UserDeviceId::WIFI_SDIO, ChannelId::WIFI);

    constexpr DeviceDriver USB({.name_ = "usb", .file_ = "drivers/usb.drv", .at_boot_ = true}, UserDeviceId::USB, ChannelId::USB);

    constexpr Service FILESYSTEM({.name_ = "filesystem", .file_ = "services/filesystem.svc", .bundled_ = "bundle:filesystem", .at_boot_ = true},
                                 ChannelId::FILESYSTEM, ChannelId::SD_CARD, FILESYSTEM_MAX_HEAP);

    constexpr Service NETWORK({.name_ = "network", .file_ = "services/network.svc", .argument_ = NetworkServiceArgument, .at_boot_ = true},
                              ChannelId::NETWORK, ChannelId::WIFI, NETWORK_MAX_HEAP);

    constexpr Service COMMAND_LINE({.name_ = "cli", .file_ = "services/cli.svc", .bundled_ = "bundle:cli"}, {}, CLI_CALLS, CLI_MAX_HEAP, CLI_SYSTEM);

    //  In ProgramId's order

    constexpr minstd::reference_wrapper<const SystemProgram> SYSTEM_PROGRAMS[] = {HW_RNG, CONSOLE, VIDEO, SD_CARD, WIFI, USB, FILESYSTEM, NETWORK, COMMAND_LINE};

    constexpr uint32_t SYSTEM_PROGRAM_COUNT = static_cast<uint32_t>(ProgramId::SYSTEM_COUNT);

    static_assert(sizeof(SYSTEM_PROGRAMS) / sizeof(SYSTEM_PROGRAMS[0]) == SYSTEM_PROGRAM_COUNT, "a definition per program");

    //  The kernel refuses a cycle when a program opens its channel; this finds one here at build time.

    struct SystemCallGraph
    {
        ChannelCalls calls_[static_cast<uint32_t>(ChannelId::SYSTEM_COUNT)] = {};

        constexpr ChannelCalls &Of(ChannelId id)
        {
            return calls_[static_cast<uint32_t>(id)];
        }

        template <typename Action>
        constexpr void ForEach(Action &&action)
        {
            for (ChannelCalls &channel : calls_)
            {
                action(channel);
            }
        }
    };

    constexpr bool ProgramsFormACycle()
    {
        SystemCallGraph graph;

        for (const SystemProgram &program : SYSTEM_PROGRAMS)
        {
            program.Served().ForEach([&graph, &program](ChannelId id)
                                     {
                                         graph.Of(id).calls_ = program.Called();
                                         return true;
                                     });
        }

        for (const SystemProgram &program : SYSTEM_PROGRAMS)
        {
            if (WouldFormCycle(graph, program.Served(), program.Called()))
            {
                return true;
            }
        }

        return false;
    }

    static_assert(!ProgramsFormACycle(), "no program may call itself, through others or not");

    system_stats::KernelCounterStatistic<system_stats::KernelStatisticId::PROGRAM_STARTS>
        program_starts("programs", "starts", "driver and service processes started, restarts included", 0);

    system_stats::KernelCounterStatistic<system_stats::KernelStatisticId::PROGRAM_RESTARTS>
        program_restarts("programs", "restarts", "driver and service processes started again after exiting", 0);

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
            : bytes_(length)
        {
        }

        const PageBuffer bytes_;
        PassedStatePointer next_;
    };

    //  What a program leaves for the one that replaces it, piece by piece.  The programs' own calls and the manager all use it,
    //      and nothing is allocated, freed or copied under its lock.

    class ProgramHandover
    {
    public:
        //  For the swap that begins.  With 'drop' what is passed on is thrown away, and the program can't tell.

        void Begin(bool drop)
        {
            Free(TakeAll(drop));
        }

        void Discard()
        {
            Begin(false);
        }

        //  A null 'piece' is none.  PROGRAM_NO_SWAP unless 'allowed' still holds under the lock, so that nothing follows a Discard().

        template <typename Allowed>
        int Replace(PassedStatePointer piece, Allowed allowed)
        {
            PassedStatePointer replaced;

            {
                Guard guard(lock_);

                if (!allowed())
                {
                    return PROGRAM_NO_SWAP;
                }

                pieces_ = piece ? 1 : 0;
                replaced = minstd::move(first_);
                first_ = drop_ ? PassedStatePointer() : minstd::move(piece);
            }

            Free(minstd::move(replaced));

            return PROGRAM_SUCCESS;
        }

        template <typename Allowed>
        int Append(PassedStatePointer piece, uint64_t most_pieces, Allowed allowed)
        {
            Guard guard(lock_);

            if (!allowed())
            {
                return PROGRAM_NO_SWAP;
            }

            if (pieces_ >= most_pieces)
            {
                return PROGRAM_STATE_TOO_LONG;
            }

            pieces_++;

            if (drop_)
            {
                return PROGRAM_SUCCESS;
            }

            minstd::reference_wrapper<PassedStatePointer> end(first_);

            while (end.get())
            {
                end = minstd::reference_wrapper<PassedStatePointer>(end.get()->next_);
            }

            end.get() = minstd::move(piece);

            return PROGRAM_SUCCESS;
        }

        //  The first piece left, null if there is none.  One longer than 'capacity' stays.

        PassedStatePointer Take(uint64_t capacity, uint64_t &length)
        {
            Guard guard(lock_);

            length = first_ ? first_->bytes_.Length() : 0;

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

    struct ProgramProcess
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

    //  wanted_ and the requests are written by other tasks, and phase_ and ready_ by the programs' own calls too; the rest
    //      only by the manager task.  Status readers may see a slot mid-update, which costs them nothing worse than a
    //      stale count.

    struct ProgramSlot
    {
        minstd::atomic<bool> wanted_{false};
        minstd::atomic<bool> restart_requested_{false};
        minstd::atomic<bool> swap_requested_{false};
        minstd::atomic<bool> drop_requested_{false};    //  the swap requested is to drop the program's state
        minstd::atomic<uint32_t> state_{static_cast<uint32_t>(ProgramState::STOPPED)};
        minstd::atomic<uint32_t> starts_{0};
        minstd::atomic<uint32_t> exits_{0};
        minstd::atomic<uint32_t> kills_{0};
        minstd::atomic<uint32_t> last_restart_delay_ms_{0};
        minstd::atomic<uint32_t> swaps_{0};
        minstd::atomic<uint32_t> failed_swaps_{0};
        minstd::atomic<uint32_t> rollbacks_{0};
        minstd::atomic<uint32_t> version_{0};
        minstd::string_view last_swap_failure_;     //  written before failed_swaps_ counts it

        BasicProgramFiles<KeptProgramFile> files_;
        KeptProgramFilePointer staged_file_;        //  the swap's new process's, once it has loaded it

        ProgramProcess processes_[2];
        minstd::atomic<uint32_t> serving_{0};       //  the program's process; the other is a swap's, or nothing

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
        ChannelSet awaited_channels_;               //  from QUIESCING: those the new process is to serve, whose callers are parked

        //  What the old process had when it handed over, written before the phase that says so.

        ChannelSet handed_channels_;
        UserDeviceSet handed_devices_;

        ProgramHandover handover_;

#ifdef WITH_TESTS
        minstd::string_view next_file_;             //  a literal, written before has_next_file_ is set
        minstd::atomic<bool> has_next_file_{false};
#endif

        ProgramState State() const
        {
            return static_cast<ProgramState>(state_.load(minstd::memory_order_acquire));
        }

        void SetState(ProgramState state)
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

        ProgramProcess &Serving()
        {
            return processes_[serving_.load(minstd::memory_order_acquire)];
        }

        const ProgramProcess &Serving() const
        {
            return processes_[serving_.load(minstd::memory_order_acquire)];
        }

        //  The program has yet to show that it runs well.

        bool Unsettled() const
        {
            return (next_delay_ > FIRST_RESTART_DELAY) || files_.OnTrial();
        }

        void NoteVersion()
        {
            version_.store(files_.Bytes().le32(PROGRAM_FILE_RECORD_OFFSET + offsetof(ProgramRecord, version_)));
        }

        //  A program that names no layout passes on nothing that its clients would miss.

        bool StagedFileReadsState() const
        {
            constexpr size_t LAYOUT = PROGRAM_FILE_RECORD_OFFSET + offsetof(ProgramRecord, state_layout_);
            const uint32_t passed = files_.Bytes().le32(LAYOUT);

            return (passed == 0) || (staged_file_->bytes().le32(LAYOUT) == passed);
        }

        ProgramProcess &Other()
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

            if (State() == ProgramState::RESTART_PENDING)
            {
                consider(restart_at_);
            }

            if ((phase == SwapPhase::STAGING) || (phase == SwapPhase::QUIESCING))
            {
                consider(swap_deadline_);
            }

            if ((State() == ProgramState::RUNNING) && Unsettled())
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

    //  One that is known from its file.  What the definition refers to is here too, so it stays where it is.

    class FoundProgram
    {
    public:
        FoundProgram(const NewProgramFile &program, minstd::string_view file)
            : name_(program.name_.data(), program.name_.length()),
              file_(file.data(), file.length()),
              program_(program.kind_,
                       {.name_ = minstd::string_view(name_.data(), name_.length()),
                        .file_ = minstd::string_view(file_.data(), file_.length()),
                        .bundled_ = {},
                        .at_boot_ = program.file_.grants_.at_boot_,
                        .background_ = program.file_.grants_.background_},
                       MostOf(program))
        {
        }

        const SystemProgram &Program() const
        {
            return program_;
        }

        ProgramSlot &Slot()
        {
            return slot_;
        }

    private:
        const minstd::fixed_string<PROGRAM_NAME_LENGTH> name_;
        const minstd::fixed_string<MAX_FILENAME_LENGTH> file_;
        const SystemProgram program_;
        ProgramSlot slot_;

        //  Of a later file: no other channel to serve and no other device, as they have been checked against the other programs' here.

        static ProgramLimits MostOf(const NewProgramFile &program)
        {
            ProgramLimits most = LimitsOfKind(program.kind_);

            most.serves_any_other_ = false;
            most.serves_ = program.file_.grants_.table_.Served();
            most.devices_ = {};

            for (const UserDeviceId device : program.file_.grants_.table_.Devices())
            {
                most.devices_.Add(device);
            }

            return most;
        }
    };

    ProgramSlot system_slots[SYSTEM_PROGRAM_COUNT];
    AppendOnlyList<FoundProgram> found_programs;
    task::Mutex registration_lock;

    uint32_t ProgramCount()
    {
        return SYSTEM_PROGRAM_COUNT + found_programs.Size();
    }

    //  'id' is below ProgramCount().

    FoundProgram &FoundProgramAt(uint32_t id)
    {
        return found_programs.At(id - SYSTEM_PROGRAM_COUNT)->get();
    }

    const SystemProgram &ProgramOf(uint32_t id)
    {
        return (id < SYSTEM_PROGRAM_COUNT) ? SYSTEM_PROGRAMS[id].get() : FoundProgramAt(id).Program();
    }

    ProgramSlot &SlotAt(uint32_t id)
    {
        return (id < SYSTEM_PROGRAM_COUNT) ? system_slots[id] : FoundProgramAt(id).Slot();
    }

    bool Exists(ProgramId id)
    {
        return static_cast<uint32_t>(id) < ProgramCount();
    }

    task::IODoorbell manager_doorbell;

    minstd::atomic<bool> boot_filesystem_served{false};

    class ProgramManagerTask : public Runnable
    {
    public:
        void Run() override
        {
            for (uint32_t id = 0; id < ProgramCount(); id++)
            {
                if (ProgramOf(id).StartsAtBoot())
                {
                    SlotAt(id).wanted_.store(true, minstd::memory_order_release);
                }
            }

            for (;;)
            {
                const auto now = PhysicalTimer::Now();
                bool timed = false;
                time_point<nanoseconds> next_wake;

                for (uint32_t id = 0; id < ProgramCount(); id++)
                {
                    Step(id, now);

                    time_point<nanoseconds> slot_wake;

                    if (SlotAt(id).NextWake(slot_wake) && (!timed || (slot_wake < next_wake)))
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
            ProgramSlot &slot = SlotAt(id);

            if ((slot.Other().Id() != 0) && slot.Other().Released() && (slot.Phase() == SwapPhase::NONE))
            {
                slot.Other().id_.store(0, minstd::memory_order_release);
            }

            StepProgram(id, now);
            StepParking(id, now);
        }

        static void StepProgram(uint32_t id, time_point<nanoseconds> now)
        {
            ProgramSlot &slot = SlotAt(id);
            ProgramProcess &process = slot.Serving();
            const SystemProgram &program = ProgramOf(id);
            const bool wanted = slot.wanted_.load(minstd::memory_order_acquire);
            const bool restart = slot.restart_requested_.exchange(false, minstd::memory_order_acq_rel);
            const bool swapping = (slot.Phase() != SwapPhase::NONE);

            switch (slot.State())
            {
            case ProgramState::STOPPED:
            case ProgramState::REFUSED:
            case ProgramState::NO_DEVICE:          //  only ever reported, for STOPPED
                slot.swap_requested_.store(false, minstd::memory_order_release);

                if (wanted && (!program.OnTheCard() || boot_filesystem_served.load(minstd::memory_order_acquire)))
                {
                    slot.next_delay_ = FIRST_RESTART_DELAY;
                    Launch(id, now);
                }
                break;

            case ProgramState::RUNNING:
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
                            FailSwap(id, "it was stopped");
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

                    FailSwap(id, adopting ? "the new process exited as it took over" : "the old process exited");

                    if (adopting && wanted)
                    {
                        RollBack(id);
                    }
                }

                slot.exits_.fetch_add(1);

                if (!wanted)
                {
                    LogInfo("%s '%s' (process %u) exited, and stays stopped\n", ToString(program.Kind()).data(), program.Name().data(), process.Id());
                    process.id_.store(0);
                    SetDown(id, ProgramState::STOPPED);
                    break;
                }

                //  Its file won't be any better in 100 ms.

                if (slot.refused_.load(minstd::memory_order_acquire) == process.Id())
                {
                    if (program.Required())
                    {
                        StopForWantOf(program);
                    }

                    LogError("%s '%s' stays down\n", ToString(program.Kind()).data(), program.Name().data());
                    slot.wanted_.store(false, minstd::memory_order_release);
                    process.id_.store(0);
                    SetDown(id, ProgramState::REFUSED);
                    break;
                }

                if (slot.files_.Exited())
                {
                    NoteRollBack(id);
                }

                LogError("%s '%s' (process %u) exited: restarting in %ld ms\n", ToString(program.Kind()).data(), program.Name().data(), process.Id(), slot.next_delay_.count());

                process.id_.store(0);
                ScheduleRestart(slot, now);
                break;

            case ProgramState::RESTART_PENDING:
                if (!wanted)
                {
                    SetDown(id, ProgramState::STOPPED);
                }
                else if (now >= slot.restart_at_)
                {
                    program_restarts.Increment();
                    Launch(id, now);
                }
                break;
            }
        }

        static void SetDown(uint32_t id, ProgramState state)
        {
            ParkCallersWhenServerExits(ProgramOf(id).Served(), milliseconds(0));

            if (ProgramOf(id).OnTheCard())
            {
                SlotAt(id).files_.Forget();
            }

            SlotAt(id).SetState(state);
        }

        //  The file the program was started from, once its process has loaded it.

        static void KeepFile(ProgramSlot &slot)
        {
            KeptProgramFilePointer file = TakeFile(slot.Serving());

            if (file)
            {
                slot.files_.Started(minstd::move(file));
                slot.NoteVersion();
            }
        }

        static KeptProgramFilePointer TakeFile(const ProgramProcess &process)
        {
            auto task = task::GetTaskManager().FindTask(process.task_id_);

            return task.has_value() ? static_cast<task::TaskImpl &>(*task).TakeProgramFile() : KeptProgramFilePointer();
        }

        //  With the program's process released, or never to load again.

        static void RollBack(uint32_t id)
        {
            if (SlotAt(id).files_.RollBack())
            {
                NoteRollBack(id);
            }
        }

        static void NoteRollBack(uint32_t id)
        {
            ProgramSlot &slot = SlotAt(id);
            const uint32_t failed = slot.version_.load();

            slot.NoteVersion();
            slot.rollbacks_.fetch_add(1);
            slot.next_delay_ = FIRST_RESTART_DELAY;

            LogError("%s '%s': version %u keeps failing, so version %u is back\n", ToString(ProgramOf(id).Kind()).data(), ProgramOf(id).Name().data(), failed, slot.version_.load());
        }

        //  Without a console, an SD card or its files there is nothing to go on to.

        static void StopForWantOf(const SystemProgram &program)
        {
            UseEL2Console();
            printf("The system can't run without the '%s' %s: check boot_bundle.bin.  Halting.\n", program.Name().data(),
                   (program.Kind() == ProgramKind::SERVICE) ? "service" : "driver");
            PowerManager().Halt();
        }

        //  One step of a swap, or the start of one that was asked for.  Both processes are alive as far as the manager
        //      knows, and the program is wanted.

        static void StepSwap(uint32_t id, time_point<nanoseconds> now)
        {
            ProgramSlot &slot = SlotAt(id);
            ProgramProcess &other = slot.Other();
            const SystemProgram &program = ProgramOf(id);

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

                if (!Fork(id, other, now, program.CardFile(), {}))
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

                    const auto successor = task::GetTaskManager().FindTask(other.task_id_);

                    if (!successor.has_value())
                    {
                        FailSwap(id, "the new process exited");
                        break;
                    }

                    //  It is waiting to take over, so they are final.

                    const GrantTable &grants = static_cast<const task::TaskImpl &>(*successor).Grants();

                    if (!grants.Covers(ChannelsServedBy(slot.Serving().Id()), DevicesOwnedBy(slot.Serving().Id())))
                    {
                        FailSwap(id, "the new version may not use a channel or device that the running one has");
                        break;
                    }

                    if (ServerWouldCallItself(grants.Served(), grants.Called()))
                    {
                        FailSwap(id, "the new version would call itself");
                        break;
                    }

                    slot.awaited_channels_ = grants.Served();

                    //  Of the old process's time, none is lost to the checks.

                    const auto asked = PhysicalTimer::Now();

                    slot.swap_deadline_ = asked + QUIESCE_LIMIT;
                    slot.park_deadline_ = asked + PARK_LIMIT;
                    slot.parking_ = true;
                    slot.SetPhase(SwapPhase::QUIESCING);
                    CloseChannelAdmission(slot.awaited_channels_, PARK_LIMIT);

                    //  A server's receive tells it.

                    if (!program.Serves())
                    {
                        RaiseProcessEvents(slot.Serving().task_id_, EVENT_HAND_OVER);
                    }
                }
                break;

            case SwapPhase::QUIESCING:
                if ((other.Released() || (now >= slot.swap_deadline_)) && slot.ChangePhase(SwapPhase::QUIESCING, SwapPhase::NONE))
                {
                    OpenChannelAdmission(slot.awaited_channels_);
                    FailSwap(id, other.Released() ? "the new process exited" : "the old process did not hand over in time");
                }
                break;

            case SwapPhase::HANDING_OVER:
                break;

            case SwapPhase::HANDED_OVER:
                if (program.HasReset() && !other.Released())
                {
                    NotifyChannelsReset(slot.handed_channels_);
                    program.Reset();
                }

                if (!GiveToSuccessor(slot))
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
                if (!ChannelAdmissionClosed(slot.awaited_channels_))
                {
                    LogInfo("%s '%s' swapped: process %u took over from %u\n", ToString(program.Kind()).data(), program.Name().data(), slot.Serving().Id(), other.Id());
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

        //  The old process's devices and channels to the new one.  It may have opened one since the swap began, so what the new one may
        //      have is checked once more.

        static bool GiveToSuccessor(ProgramSlot &slot)
        {
            const uint32_t from = slot.Serving().Id();
            const uint32_t to = slot.Other().Id();
            const auto found = task::GetTaskManager().FindTask(slot.Other().task_id_);

            if (slot.Other().Released() || !found.has_value())
            {
                return false;
            }

            const task::TaskImpl &successor = static_cast<const task::TaskImpl &>(*found);

            return successor.Grants().Covers(slot.handed_channels_, slot.handed_devices_) && ReassignUserDevices(slot.handed_devices_, from, to) &&
                   RebindChannels(slot.handed_channels_, from, successor);
        }

        //  Callers wait for the program that serves next, but no longer than their limit, nor for one that isn't coming.

        static void StepParking(uint32_t id, time_point<nanoseconds> now)
        {
            ProgramSlot &slot = SlotAt(id);
            const ChannelSet &channels = ProgramOf(id).Served();

            if (slot.Phase() != SwapPhase::NONE)
            {
                return;
            }

            if (!ChannelAdmissionClosed(channels))
            {
                slot.parking_ = false;
                return;
            }

            //  An exit, or StartProgram(), closes admission without the manager.

            if (!slot.parking_)
            {
                slot.parking_ = true;
                slot.park_deadline_ = now + RESTART_PARK_LIMIT;
            }

            const ProgramState state = slot.State();
            const bool down = ((state == ProgramState::STOPPED) || (state == ProgramState::REFUSED)) && !slot.wanted_.load(minstd::memory_order_acquire);
            const bool restarts_too_late = (state == ProgramState::RESTART_PENDING) && (slot.restart_at_ >= slot.park_deadline_);

            if ((now >= slot.park_deadline_) || down || restarts_too_late)
            {
                OpenChannelAdmission(channels);
                slot.parking_ = false;
            }
        }

        //  Callers wait through the program's next exit if it will be restarted soon enough.

        static void ParkThroughRestart(uint32_t id)
        {
            ParkCallersWhenServerExits(ProgramOf(id).Served(), (SlotAt(id).next_delay_ < MAX_PARKED_DELAY) ? RESTART_PARK_LIMIT : milliseconds(0));
        }

        //  Discards the swap's other process.  Admission stays as it is.

        static void FailSwap(uint32_t id, const char *reason)
        {
            ProgramSlot &slot = SlotAt(id);

            LogWarning("%s '%s' not swapped: %s\n", ToString(ProgramOf(id).Kind()).data(), ProgramOf(id).Name().data(), reason);

            //  Killed before the phase changes, or it might find there is no swap and open the program's channel.

            Discard(slot.Other());
            slot.staged_file_ = KeptProgramFilePointer();
            slot.last_swap_failure_ = minstd::string_view(reason);
            slot.SetPhase(SwapPhase::NONE);
            slot.handover_.Discard();
            slot.failed_swaps_.fetch_add(1);
        }

        //  One that can't be killed has exited, perhaps before its id was recorded for the reaper's notice.

        static void Discard(ProgramProcess &process)
        {
            if (!KillProcess(process))
            {
                process.released_.store(true, minstd::memory_order_release);
            }
        }

        static bool KillProcess(ProgramProcess &process)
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
            ProgramSlot &slot = SlotAt(id);
            ProgramProcess &process = slot.Serving();

            if (restarting)
            {
                NotifyChannelServerExiting(process.Id());
                LogWarning("%s '%s' (process %u) killed to restart it\n", ToString(ProgramOf(id).Kind()).data(), ProgramOf(id).Name().data(), process.Id());
            }
            else
            {
                ParkCallersWhenServerExits(ProgramOf(id).Served(), milliseconds(0));
                LogInfo("%s '%s' (process %u) killed to stop it\n", ToString(ProgramOf(id).Kind()).data(), ProgramOf(id).Name().data(), process.Id());
            }

            slot.kills_.fetch_add(1);

            if (!KillProcess(process))
            {
                LogError("%s '%s' (process %u) could not be killed\n", ToString(ProgramOf(id).Kind()).data(), ProgramOf(id).Name().data(), process.Id());
            }
        }

        static void ScheduleRestart(ProgramSlot &slot, time_point<nanoseconds> now)
        {
            slot.restart_at_ = now + slot.next_delay_;
            slot.last_restart_delay_ms_.store(static_cast<uint32_t>(slot.next_delay_.count()));
            slot.next_delay_ = (slot.next_delay_ * 2 < MAX_RESTART_DELAY) ? slot.next_delay_ * 2 : MAX_RESTART_DELAY;
            slot.SetState(ProgramState::RESTART_PENDING);
        }

        static void Launch(uint32_t id, time_point<nanoseconds> now)
        {
            ProgramSlot &slot = SlotAt(id);

            ParkThroughRestart(id);
            CloseChannelAdmissionUntilServed(ProgramOf(id).Served(), RESTART_PARK_LIMIT);

            ProgramOf(id).Reset();

            if (!Fork(id, slot.Serving(), now, ProgramOf(id).StartFile(), slot.files_.Bytes()))
            {
                LogError("%s '%s' could not be started: retrying in %ld ms\n", ToString(ProgramOf(id).Kind()).data(), ProgramOf(id).Name().data(), slot.next_delay_.count());
                ScheduleRestart(slot, now);
                return;
            }

            slot.SetState(ProgramState::RUNNING);
        }

#ifdef WITH_TESTS
        static minstd::string_view FileToRead(ProgramSlot &slot, minstd::string_view path)
        {
            return slot.has_next_file_.exchange(false, minstd::memory_order_acq_rel) ? slot.next_file_ : path;
        }
#else
        static minstd::string_view FileToRead(ProgramSlot &, minstd::string_view path)
        {
            return path;
        }
#endif

        //  From 'kept', or if that is empty from the file 'path' names.

        static bool Fork(uint32_t id, ProgramProcess &process, time_point<nanoseconds> now, minstd::string_view path, minstd::byte_view kept)
        {
            const SystemProgram &program = ProgramOf(id);

            minstd::fixed_string<MAX_FILENAME_LENGTH> file((kept.empty() ? FileToRead(SlotAt(id), path) : path).data());

            process.released_.store(false, minstd::memory_order_release);

            auto forked = task::GetTaskManager().ForkProgramTask(file, program.Argument(), task::TaskDefinition{program.Name().data(), program.Priority()}, program.Expected(), kept);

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

            program_starts.Increment();
            SlotAt(id).starts_.fetch_add(1);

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

    ProgramManagerTask manager_task;

    bool Serving(const SystemProgram &program)
    {
        return program.Served().ForEach([](ChannelId id) { return GetChannel(id).Server() != 0; });
    }

    //  The slot of the program 'task' runs.

    minstd::optional<minstd::reference_wrapper<ProgramSlot>> SlotOf(const task::TaskImpl &task)
    {
        for (uint32_t id = 0; id < ProgramCount(); id++)
        {
            if (task.Runs(ProgramOf(id).Expected()))
            {
                return minstd::reference_wrapper<ProgramSlot>(SlotAt(id));
            }
        }

        return minstd::nullopt;
    }
}

bool StartProgramManager()
{
    auto forked = task::GetTaskManager().ForkKernelTask(&manager_task, task::TaskDefinition{"program manager", PROGRAM_MANAGER_PRIORITY});

    if (forked.Failed())
    {
        LogError("The program manager could not be started\n");
        return false;
    }

    return true;
}

void StartProgram(ProgramId id)
{
    if (Exists(id))
    {
        SlotAt(static_cast<uint32_t>(id)).wanted_.store(true, minstd::memory_order_release);

        //  After 'wanted_', or the manager could let the callers go for a program that isn't coming.

        CloseChannelAdmissionUntilServed(ProgramOf(static_cast<uint32_t>(id)).Served(), RESTART_PARK_LIMIT);
        manager_doorbell.Ring();
    }
}

void StopProgram(ProgramId id)
{
    if (Exists(id))
    {
        SlotAt(static_cast<uint32_t>(id)).wanted_.store(false, minstd::memory_order_release);
        manager_doorbell.Ring();
    }
}

void RestartProgram(ProgramId id)
{
    if (Exists(id))
    {
        SlotAt(static_cast<uint32_t>(id)).restart_requested_.store(true, minstd::memory_order_release);
        manager_doorbell.Ring();
    }
}

void RestartServer(ChannelId channel)
{
    for (uint32_t id = 0; id < ProgramCount(); id++)
    {
        if (ProgramOf(id).Served().Contains(channel))
        {
            RestartProgram(static_cast<ProgramId>(id));
        }
    }
}

bool SwapProgram(ProgramId id, SwapState state)
{
    if (!Exists(id) || (SlotAt(static_cast<uint32_t>(id)).State() != ProgramState::RUNNING))
    {
        return false;
    }

    SlotAt(static_cast<uint32_t>(id)).drop_requested_.store(state == SwapState::DROP, minstd::memory_order_release);
    SlotAt(static_cast<uint32_t>(id)).swap_requested_.store(true, minstd::memory_order_release);
    manager_doorbell.Ring();

    return true;
}

minstd::optional<ProgramId> FindProgram(minstd::string_view name)
{
    for (uint32_t id = 0; id < ProgramCount(); id++)
    {
        if (ProgramOf(id).Name() == name)
        {
            return static_cast<ProgramId>(id);
        }
    }

    return minstd::nullopt;
}

uint32_t NumberOfPrograms()
{
    return ProgramCount();
}

bool StartsAtBoot(ProgramId id)
{
    return Exists(id) && ProgramOf(static_cast<uint32_t>(id)).StartsAtBoot();
}

bool IsSystemProgramsFile(minstd::string_view file)
{
    for (const SystemProgram &program : SYSTEM_PROGRAMS)
    {
        if (program.CardFile() == file)
        {
            return true;
        }
    }

    return false;
}

RegisterProgramResult RegisterProgram(const NewProgramFile &program, minstd::string_view file)
{
    using Code = RegisterProgramResultCodes;

    const GrantTable &grants = program.file_.grants_.table_;

    LockGuard guard(registration_lock);

    if (FindProgram(program.name_))
    {
        return minstd::unexpected(Code::NAME_TAKEN);
    }

    //  One of the system's is taken whether or not its program runs.

    if (!grants.Served().ForEach([](ChannelId id) { return !ShapeOfChannel(id); }))
    {
        return minstd::unexpected(Code::CHANNEL_TAKEN);
    }

    for (uint32_t id = 0; id < ProgramCount(); id++)
    {
        for (const UserDeviceId device : grants.Devices())
        {
            if (ProgramOf(id).Devices().Contains(device))
            {
                return minstd::unexpected(Code::DEVICE_TAKEN);
            }
        }
    }

    if (file.length() > MAX_FILENAME_LENGTH)
    {
        return minstd::unexpected(Code::NO_MEMORY);
    }

    //  A channel can't be taken back, so without memory for the rest it stays taken until the next boot.

    if (!grants.Served().ForEach([&program](ChannelId id) { return AddChannel(id, ShapeByServer(program.file_.grants_.entries_, ChannelName(id))); }))
    {
        return minstd::unexpected(Code::NO_MEMORY);
    }

    const auto added = found_programs.Append(program, file);

    if (!added)
    {
        return minstd::unexpected(Code::NO_MEMORY);
    }

    return static_cast<ProgramId>(SYSTEM_PROGRAM_COUNT + added->index_);
}

minstd::string_view ToString(RegisterProgramResultCodes code)
{
    switch (code)
    {
    case RegisterProgramResultCodes::SUCCESS:
        return "registered";
    case RegisterProgramResultCodes::NAME_TAKEN:
        return "there is a driver or service of that name already";
    case RegisterProgramResultCodes::CHANNEL_TAKEN:
        return "another program serves its channel";
    case RegisterProgramResultCodes::DEVICE_TAKEN:
        return "another program has its device";
    case RegisterProgramResultCodes::NO_MEMORY:
        return "there is no memory for it";
    }

    return "unknown result";
}

#ifdef WITH_TESTS
void SetNextProgramFile(ProgramId id, minstd::string_view file)
{
    if (Exists(id))
    {
        ProgramSlot &slot = SlotAt(static_cast<uint32_t>(id));

        slot.next_file_ = file;
        slot.has_next_file_.store(true, minstd::memory_order_release);
    }
}
#endif

ProgramStatus GetProgramStatus(ProgramId id)
{
    if (!Exists(id))
    {
        return ProgramStatus{"", ProgramKind::DRIVER, ProgramState::STOPPED, 0, 0, 0, 0, 0, 0, 0, 0, 0, {}};
    }

    const ProgramSlot &slot = SlotAt(static_cast<uint32_t>(id));

    const SystemProgram &program = ProgramOf(static_cast<uint32_t>(id));

    const bool no_device = (slot.State() == ProgramState::STOPPED) && !program.DevicesPresent();

    return ProgramStatus{program.Name().data(), program.Kind(), no_device ? ProgramState::NO_DEVICE : slot.State(), slot.Serving().Id(), slot.starts_.load(),
                        slot.exits_.load(), slot.kills_.load(), slot.last_restart_delay_ms_.load(), slot.swaps_.load(), slot.failed_swaps_.load(),
                        slot.rollbacks_.load(), slot.version_.load(), slot.last_swap_failure_};
}

const char *ToString(ProgramState state)
{
    switch (state)
    {
    case ProgramState::STOPPED:
        return "stopped";
    case ProgramState::RUNNING:
        return "running";
    case ProgramState::RESTART_PENDING:
        return "restart pending";
    case ProgramState::REFUSED:
        return "refused";
    case ProgramState::NO_DEVICE:
        return "no device";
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

    const uint32_t count = ProgramCount();

    for (uint32_t id = 0; id < count; id++)
    {
        for (ProgramProcess &process : SlotAt(id).processes_)
        {
            if (process.Id() == process_id)
            {
                process.released_.store(true, minstd::memory_order_release);
                manager_doorbell.Ring();
            }
        }
    }
}

void NotifyProgramRefused(const task::TaskImpl &task)
{
    const auto found = SlotOf(task);

    if (found.has_value())
    {
        found->get().refused_.store(task.ProcessId(), minstd::memory_order_release);
    }
}

void NotifyProgramLoaded()
{
    manager_doorbell.Ring();
}

bool AwaitBundlePrograms()
{
    milliseconds waited(0);

    for (const SystemProgram &program : SYSTEM_PROGRAMS)
    {
        while (program.Required() && !Serving(program))
        {
            if (waited >= BUNDLE_PROGRAMS_LIMIT)
            {
                return false;
            }

            task::TaskImpl::GetTask().SleepFor(duration_cast<minstd::chrono::microseconds>(BUNDLE_PROGRAMS_POLL));
            waited += BUNDLE_PROGRAMS_POLL;
        }
    }

    return true;
}

void NotifyBootFilesystemServed()
{
    boot_filesystem_served.store(true, minstd::memory_order_release);
    manager_doorbell.Ring();
}

void NotifyProgramServing()
{
    manager_doorbell.Ring();
}

int TakeOverProgram(task::TaskImpl &task)
{
    const auto found = SlotOf(task);

    if (!found.has_value())
    {
        return PROGRAM_SUCCESS;
    }

    ProgramSlot &slot = found->get();
    const uint32_t process_id = task.ProcessId();

    if ((slot.Phase() == SwapPhase::NONE) || (slot.Serving().Id() == process_id))
    {
        return PROGRAM_SUCCESS;
    }

    if (!PrepareUserDevices(task) || !PrepareChannels(task))
    {
        return PROGRAM_NO_MEMORY;
    }

    slot.ready_.store(process_id, minstd::memory_order_release);
    manager_doorbell.Ring();

    //  A swap called off ends this with a kill.

    slot.swap_queue_.Wait([&slot, process_id]() { return slot.Serving().Id() == process_id; }, task::WaitReason::CHANNEL);

    return (slot.Serving().Id() == process_id) ? PROGRAM_SUCCESS : PROGRAM_INTERRUPTED;
}

//  The process unmaps its own memory, so the manager never edits page tables the reaper may be freeing.  It then stays
//      in the kernel until it is killed.

int HandOverProgram(task::TaskImpl &task)
{
    const auto found = SlotOf(task);

    if (!found.has_value() || (found->get().Serving().Id() != task.ProcessId()) || (found->get().Phase() != SwapPhase::QUIESCING))
    {
        return PROGRAM_NO_SWAP;
    }

    ProgramSlot &slot = found->get();

    switch (AwaitIdleChannels(task))
    {
    case CHANNEL_SUCCESS:
        break;

    case CHANNEL_REPLY_PENDING:
        return PROGRAM_REPLY_PENDING;

    case CHANNEL_INTERRUPTED:
        return PROGRAM_INTERRUPTED;

    default:
        return PROGRAM_NO_SWAP;
    }

    if (!slot.ChangePhase(SwapPhase::QUIESCING, SwapPhase::HANDING_OVER))
    {
        return PROGRAM_NO_SWAP;
    }

    slot.handed_channels_ = ChannelsServedBy(task.ProcessId());
    slot.handed_devices_ = DevicesOwnedBy(task.ProcessId());

    SurrenderUserDevices(task);
    SurrenderChannels(task);

    //  Fails if the program was stopped meanwhile: then it is being killed.

    slot.ChangePhase(SwapPhase::HANDING_OVER, SwapPhase::HANDED_OVER);
    manager_doorbell.Ring();

    slot.swap_queue_.Wait([]() { return false; }, task::WaitReason::CHANNEL);

    return PROGRAM_INTERRUPTED;
}

int PassProgramState(task::TaskImpl &task, uint64_t state, uint64_t length, bool append)
{
    if (length > PROGRAM_STATE_MAX)
    {
        return PROGRAM_STATE_TOO_LONG;
    }

    const auto found = SlotOf(task);

    if (!found.has_value())
    {
        return PROGRAM_NO_SWAP;
    }

    ProgramSlot &slot = found->get();

    const auto quiescing = [&slot, &task]()
    {
        return (slot.Serving().Id() == task.ProcessId()) && (slot.Phase() == SwapPhase::QUIESCING);
    };

    if (!quiescing())
    {
        return PROGRAM_NO_SWAP;
    }

    PassedStatePointer passed;

    if (length > 0)
    {
        passed = dynamic_new<PassedState>(length);

        if (!passed || !passed->bytes_.Allocated())
        {
            return PROGRAM_NO_MEMORY;
        }

        if (!task::CopyToKernelSpaceFromUserSpace(passed->bytes_.Data(), state, length))
        {
            return PROGRAM_BAD_ADDRESS;
        }
    }

    if (!append)
    {
        return slot.handover_.Replace(minstd::move(passed), quiescing);
    }

    return passed ? slot.handover_.Append(minstd::move(passed), FEW_STATE_PIECES + (task.MaxUserHeap() / PROGRAM_STATE_MAX), quiescing) : PROGRAM_SUCCESS;
}

int TakeProgramState(task::TaskImpl &task, uint64_t state, uint64_t capacity, uint64_t &length)
{
    length = 0;

    const auto found = SlotOf(task);

    if (!found.has_value() || (found->get().Serving().Id() != task.ProcessId()) || (found->get().Phase() != SwapPhase::ADOPTING))
    {
        return PROGRAM_SUCCESS;
    }

    const PassedStatePointer passed = found->get().handover_.Take(capacity, length);

    if (!passed)
    {
        return (length == 0) ? PROGRAM_SUCCESS : PROGRAM_STATE_TOO_LONG;
    }

    return task::CopyToUserSpaceFromKernelSpace(state, passed->bytes_.Data(), length) ? PROGRAM_SUCCESS : PROGRAM_BAD_ADDRESS;
}
