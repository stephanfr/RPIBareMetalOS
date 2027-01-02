// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/inspection.h"

#include <algorithm>
#include <chrono>
#include <fixed_string>
#include <format>
#include <string.h>
#include <string_view>

#include "asm_globals.h"
#include "asm_utility.h"
#include "devices/character_io.h"
#include "devices/physical_timer.h"
#include "devices/std_streams.h"
#include "devices/usb_chip.h"
#include "devices/wifi_chip.h"
#include "devices/wifi_proxy.h"
#include "devices/wifi_requests.h"
#include "net/network.h"
#include "platform/firmware_device_tree.h"
#include "platform/hypervisor.h"
#include "platform/kernel_command_line.h"
#include "platform/memory_manager.h"
#include "platform/page_buffer.h"
#include "platform/platform_info.h"
#include "processor_cores.h"
#include "psci.h"
#include "services/program_manager.h"
#include "services/record_entries.h"
#include "services/stats_db/stats_db.h"
#include "task/task_impl.h"
#include "task/tasks.h"
#include "task/user_access.h"
#include "uapi/inspection.h"
#include "uapi/management.h"
#include "uapi/program_record.h"
#include "uapi/system_calls.h"

namespace
{
    using minstd::byte_view;
    using minstd::string_view;

    //  Where the caller wants what, in its own memory.

    struct Destination
    {
        uint64_t first_;
        uint64_t reply_;
        uint64_t length_;
    };

    //  Cut to fit.  The rest of the field is zero already.

    template <size_t N>
    void SetText(char (&field)[N], string_view text)
    {
        memcpy(field, text.data(), minstd::min<size_t>(text.length(), N - 1));
    }

    //  The entries a call returns, gathered here first: the lists are walked under conditions that a copy to user memory, which
    //      may fault, can't be made in.

    template <typename Entry>
    class EntryPage
    {
    public:
        explicit EntryPage(const Destination &destination)
            : destination_(destination),
              capacity_(minstd::min<size_t>(destination.length_, INSPECTION_REPLY_MAX) / sizeof(Entry)),
              pages_(capacity_ * sizeof(Entry)),
              entries_(reinterpret_cast<Entry *>(pages_.Data()))
        {
            if (pages_.Allocated())
            {
                memset(pages_.Data(), 0, pages_.Length());      //  nothing else of the kernel's memory goes out
            }
        }

        //  False once there is room for no more.

        template <typename Fill>
        bool Add(Fill fill)
        {
            if (!pages_.Allocated() || (count_ == capacity_))
            {
                return false;
            }

            if (seen_++ >= destination_.first_)
            {
                fill(entries_[count_++]);
            }

            return true;
        }

        int Send()
        {
            if (capacity_ == 0)
            {
                return MANAGEMENT_BAD_REQUEST;
            }

            if (!pages_.Allocated())
            {
                return MANAGEMENT_NO_MEMORY;
            }

            if ((count_ != 0) && !task::CopyToUserSpaceFromKernelSpace(destination_.reply_, entries_, count_ * sizeof(Entry)))
            {
                return MANAGEMENT_BAD_ADDRESS;
            }

            return static_cast<int>(count_);
        }

    private:
        const Destination destination_;
        const size_t capacity_;
        const PageBuffer pages_;
        Entry *const entries_;                  //  in the pages
        size_t count_ = 0;
        uint64_t seen_ = 0;
    };

    string_view CoreState(uint32_t core)
    {
        static constexpr string_view NAMES[] = {
            "NotStarted", "StartedInEL3", "StartedInEL2", "ConfiguringStacks", "SpinningInEL1", "InitializingKernel",
            "JumpedToKernelMain", "JumpedToSecondaryMain", "WaitingInSecondaryMain", "ExecutingApp", "Parked"};

        const uint32_t state = __core_state[core].load();

        return (state < sizeof(NAMES) / sizeof(NAMES[0])) ? NAMES[state] : string_view("Unknown");
    }

    template <typename Symbol>
    uint64_t AddressOf(const Symbol &symbol)
    {
        return reinterpret_cast<uint64_t>(&symbol);
    }

    void SetRegions(MemoryRegionInformation (&regions)[INSPECTION_REGIONS])
    {
        const struct
        {
            string_view name_;
            uint64_t start_;
            uint64_t end_;
        } known[INSPECTION_REGIONS] = {
            {"BSS", AddressOf(__bss_start), AddressOf(__bss_end)},
            {"Init Array", AddressOf(__init_array_start), AddressOf(__init_array_end)},
            {"Static Heap", AddressOf(__static_heap_start), AddressOf(__static_heap_end)},
            {"Dynamic Heap", AddressOf(__dynamic_heap_start), AddressOf(__dynamic_heap_end)},
            {"Core Initialization Stacks", AddressOf(__per_core_initialization_stack_bottom), AddressOf(__per_core_initialization_stack_top)},
        };

        for (size_t i = 0; i < INSPECTION_REGIONS; i++)
        {
            SetText(regions[i].name_, known[i].name_);
            regions[i].start_ = known[i].start_;
            regions[i].end_ = known[i].end_;
        }
    }

    void SetSystem(SystemInformation &system)
    {
        const PlatformInfo &platform = GetPlatformInfo();
        minstd::fixed_string<128> text;

        SetText(system.board_, string_view(platform.GetBoardTypeName()));
        SetText(system.host_, string_view(ToString(platform.GetHostType())));
        platform.DecodeBoardRevision(text);
        SetText(system.board_revision_text_, text);
        SetText(system.mac_address_, platform.GetBoardMACAddress().to_string());
        SetText(system.console_, string_view(stdout->Name()));
        system.board_serial_number_ = platform.GetBoardSerialNumber();
        system.has_usb_ = UsbPresent() ? 1 : 0;
        system.board_model_ = platform.GetBoardModelNumber();
        system.board_revision_ = platform.GetBoardRevision();

        //  Only this system's supervisor knows the SiP calls: any other firmware refuses them.

        system.kernel_exception_level_ = GetExceptionLevel();
        system.psci_version_ = static_cast<uint32_t>(PSCICall(PSCI_VERSION));
        system.supervisor_version_ = static_cast<int32_t>(PSCICall(SUPERVISOR_SIP_VERSION));
        system.supervisor_can_reset_ = (PSCICall(PSCI_FEATURES, PSCI_SYSTEM_RESET) == PSCI_RET_SUCCESS) ? 1 : 0;

        if (system.supervisor_version_ > 0)
        {
            system.supervisor_power_base_ = static_cast<uint64_t>(PSCICall(SUPERVISOR_SIP_PM_BASE));
        }

        const Hypervisor::VersionInfo hypervisor = Hypervisor::Version();

        system.hypervisor_major_ = hypervisor.major;
        system.hypervisor_minor_ = hypervisor.minor;
        system.hypervisor_abi_major_ = hypervisor.abi_major;
        system.hypervisor_abi_minor_ = hypervisor.abi_minor;

        system.counter_frequency_ = GetCounterFrequency();
        system.uptime_us_ = minstd::chrono::duration_cast<minstd::chrono::microseconds>(PhysicalTimer::UptimeSinceBoot()).count();

        system.memory_base_ = platform.GetMemoryBaseAddress();
        system.free_pages_ = GetMemoryManager().FreePages();
        system.pages_ = GetMemoryManager().NumberOfPages();
        system.videocore_base_ = __videocore_memory_base;
        system.videocore_size_ = __videocore_memory_size_in_bytes;

        uint32_t aperture_base = 0;
        uint32_t aperture_size = 0;

        if (KernelCommandLine::VideocoreMemoryBase(aperture_base) && KernelCommandLine::VideocoreMemorySize(aperture_size))
        {
            system.videocore_aperture_base_ = aperture_base;
            system.videocore_aperture_size_ = aperture_size;
        }

        SetRegions(system.regions_);

        system.cores_ = minstd::min<uint32_t>(__number_of_cores_available, INSPECTION_CORES);

        for (uint32_t core = 0; core < system.cores_; core++)
        {
            SetText(system.core_states_[core], CoreState(core));
        }

        const FirmwareDeviceTreeCapture &capture = GetFirmwareDeviceTreeCapture();
        const DeviceTree &tree = GetFirmwareDeviceTree();

        system.device_tree_address_ = capture.physical_address;
        system.device_tree_size_ = tree.IsValid() ? tree.TotalSize() : 0;
        SetText(system.device_tree_status_, string_view(ToString(capture.status)));

        SetText(system.command_line_, KernelCommandLine::RawCommandLine());
    }

    int InspectSystem(const Destination &destination)
    {
        EntryPage<SystemInformation> page(destination);

        page.Add(SetSystem);

        return page.Send();
    }

    int InspectTasks(const Destination &destination)
    {
        EntryPage<TaskInformation> page(destination);

        task::GetTaskManager().VisitTaskList([&page](const task::Task &task) -> task::TaskListVisitorCallbackStatus
        {
            const bool more = page.Add([&task](TaskInformation &entry)
            {
                char id[UUID::UUID_STRING_BUFFER_SIZE];

                SetText(entry.id_, string_view(task.ID().ToString(id)));
                SetText(entry.name_, task.Name());
                SetText(entry.state_, string_view(ToString(task.State())));

                if (task.State() == task::Task::ExecutionState::WAITING)
                {
                    SetText(entry.waits_for_, string_view(ToString(task.CurrentWaitReason())));
                }

                entry.runtime_us_ = task.Runtime().count();
                entry.timeslices_ = task.TimeslicesGranted();
                entry.core_ = task.CurrentCore();
                entry.flags_ = (task.State() == task::Task::ExecutionState::ZOMBIE) ? TASK_INFORMATION_EXITED : 0;
            });

            return more ? task::TaskListVisitorCallbackStatus::NEXT : task::TaskListVisitorCallbackStatus::FINISHED;
        });

        return page.Send();
    }

    int InspectPrograms(const Destination &destination)
    {
        EntryPage<ProgramInformation> page(destination);

        for (uint32_t id = 0; id < static_cast<uint32_t>(ProgramId::COUNT); id++)
        {
            page.Add([id](ProgramInformation &entry)
            {
                const ProgramStatus status = GetProgramStatus(static_cast<ProgramId>(id));

                SetText(entry.name_, string_view(status.name));
                SetText(entry.state_, string_view(ToString(status.state)));
                SetText(entry.last_swap_failure_, status.last_swap_failure);
                entry.process_id_ = status.process_id;
                entry.version_ = status.version;
                entry.starts_ = status.starts;
                entry.exits_ = status.exits;
                entry.kills_ = status.kills;
                entry.swaps_ = status.swaps;
                entry.failed_swaps_ = status.failed_swaps;
                entry.rollbacks_ = status.rollbacks;
                entry.last_restart_delay_ms_ = status.last_restart_delay_ms;
                entry.kind_ = static_cast<uint32_t>(status.kind);
            });
        }

        return page.Send();
    }

    using attributes_text = minstd::fixed_string<sizeof(GrantInformation::attributes_)>;

    //  As the text of the record has them (userland/tools/program_record.py).

    attributes_text TextOfAttributes(byte_view attributes)
    {
        constexpr string_view CUT_OFF = "...";

        attributes_text text;

        for (AttributeReader reader(attributes); !reader.Done();)
        {
            const AttributeReader::Result attribute = reader.Next();

            if (!attribute)
            {
                break;
            }

            const bool quoted = (attribute->value_type_ == PROGRAM_VALUE_TEXT) && (attribute->text_[0] != '/');
            minstd::fixed_string<32> number;

            if (attribute->value_type_ == PROGRAM_VALUE_NUMBER)
            {
                minstd::format(number, " {}", attribute->number_);
            }

            const size_t length = 1 + attribute->name_.length() + number.length() + ((attribute->value_type_ == PROGRAM_VALUE_TEXT) ? attribute->text_.length() + 3 : 0);

            if (text.length() + length + CUT_OFF.length() + 1 >= sizeof(GrantInformation::attributes_))
            {
                text.append(CUT_OFF.data(), CUT_OFF.length());
                break;
            }

            text += text.empty() ? "" : " ";
            text.append(attribute->name_.data(), attribute->name_.length());
            text += number;

            if (attribute->value_type_ == PROGRAM_VALUE_TEXT)
            {
                text += quoted ? " \"" : " ";
                text.append(attribute->text_.data(), attribute->text_.length());
                text += quoted ? "\"" : "";
            }
        }

        return text;
    }

    //  False once there is room for no more.

    bool AddGrants(EntryPage<GrantInformation> &page, const task::TaskImpl &task)
    {
        const auto add = [&page, &task](uint32_t type, string_view name, string_view attributes = {}, uint64_t max_heap = 0)
        {
            return page.Add([&](GrantInformation &entry)
            {
                SetText(entry.program_, task.ProgramName());
                SetText(entry.name_, name);
                SetText(entry.attributes_, attributes);
                entry.process_id_ = task.ProcessId();
                entry.type_ = type;
                entry.max_heap_ = max_heap;
            });
        };

        if (!add(GRANT_INFORMATION_PROGRAM, {}, {}, task.MaxUserHeap()))
        {
            return false;
        }

        for (EntryReader reader(task.GrantEntries()); !reader.Done();)
        {
            const EntryReader::Result entry = reader.Next();

            if (!entry)
            {
                break;
            }

            const attributes_text attributes = TextOfAttributes(entry->attributes_);

            if (!add(entry->type_, entry->name_, string_view(attributes.data(), attributes.length())))
            {
                return false;
            }
        }

        return true;
    }

    int InspectGrants(const Destination &destination)
    {
        EntryPage<GrantInformation> page(destination);

        task::GetTaskManager().VisitTaskList([&page](const task::Task &visited) -> task::TaskListVisitorCallbackStatus
        {
            const task::TaskImpl &task = static_cast<const task::TaskImpl &>(visited);

            if (!task.FinalGrants() || task.ProgramName().empty() || (task.State() == task::Task::ExecutionState::ZOMBIE))
            {
                return task::TaskListVisitorCallbackStatus::NEXT;
            }

            return AddGrants(page, task) ? task::TaskListVisitorCallbackStatus::NEXT : task::TaskListVisitorCallbackStatus::FINISHED;
        });

        return page.Send();
    }

    template <typename Value>
    bool AddStatistic(EntryPage<StatisticInformation> &page, const system_stats::SystemStatistic &statistic, uint32_t index, uint32_t flags, const Value &value)
    {
        return page.Add([&](StatisticInformation &entry)
        {
            entry.process_id_ = statistic.ProcessId();
            entry.id_ = statistic.id();
            entry.index_ = index;
            entry.flags_ = flags;
            SetText(entry.kind_, string_view(system_stats::ToString(statistic.Kind())));
            SetText(entry.group_, string_view(statistic.Group()));
            SetText(entry.name_, string_view(statistic.Name()));

            if (value.Successful())
            {
                entry.value_ = *value;
                entry.flags_ |= STATISTIC_INFORMATION_VALUE;
            }
        });
    }

    int InspectStatistics(const Destination &destination)
    {
        using system_stats::SystemStatisticsDB;

        EntryPage<StatisticInformation> page(destination);

        system_stats::GetSystemStatisticsDB().ForEach([&page](const system_stats::SystemStatistic &statistic)
        {
            bool more = true;

            if (const system_stats::ArrayStatisticView *array = statistic.As<system_stats::ArrayStatisticView>(); array != nullptr)
            {
                for (uint32_t index = 0; more && (index < array->Count()); index++)
                {
                    more = AddStatistic(page, statistic, index, STATISTIC_INFORMATION_ELEMENT, array->GetValue<int64_t>(index));
                }
            }
            else
            {
                more = AddStatistic(page, statistic, 0, 0, statistic.GetValue<int64_t>());
            }

            return more ? SystemStatisticsDB::VisitAction::CONTINUE : SystemStatisticsDB::VisitAction::STOP;
        });

        return page.Send();
    }

    int InspectDeviceTree(const Destination &destination)
    {
        const DeviceTree &tree = GetFirmwareDeviceTree();

        if (!tree.IsValid() || (destination.first_ >= tree.TotalSize()))
        {
            return 0;
        }

        const size_t count = minstd::min<uint64_t>(minstd::min<uint64_t>(destination.length_, INSPECTION_REPLY_MAX), tree.TotalSize() - destination.first_);

        return task::CopyToUserSpaceFromKernelSpace(destination.reply_, tree.Blob() + destination.first_, count) ? static_cast<int>(count) : MANAGEMENT_BAD_ADDRESS;
    }

    int InspectTracedFrames(const Destination &destination)
    {
        EntryPage<TracedFrameInformation> page(destination);

        for (const string_view name : NetworkInterfaceNames())
        {
            uint32_t index = 0;
            NetworkValue<TraceText> frame = GetTracedFrame(name, index);

            while (frame)
            {
                const bool more = page.Add([&](TracedFrameInformation &entry)
                {
                    SetText(entry.interface_, name);
                    SetText(entry.text_, *frame);
                });

                if (!more)
                {
                    return page.Send();
                }

                frame = GetTracedFrame(name, ++index);
            }

            if (frame.result_code() != NetworkResult::NOT_FOUND)
            {
                return MANAGEMENT_NOT_RUNNING;
            }
        }

        return page.Send();
    }

    int InspectWiFi(const Destination &destination)
    {
        EntryPage<WiFiInformation> page(destination);

        if (WiFiPresent())
        {
            page.Add([](WiFiInformation &entry)
            {
                const WiFiLoadStatus load = GetWiFiLoadStatus();
                const WiFiLinkStatus link = GetWiFiLinkStatus();

                SetText(entry.pins_, string_view(WiFiPinout()));
                entry.served_ = WiFiServed() ? 1 : 0;
                entry.busy_ = WiFiRequestRunning() ? 1 : 0;
                entry.load_state_ = static_cast<uint32_t>(load.state);
                entry.loads_ = load.loads;
                entry.load_ms_ = static_cast<uint32_t>(load.load_ms);
                entry.clm_loaded_ = load.clm_loaded ? 1 : 0;
                entry.load_error_ = load.error;
                entry.load_detail_ = load.detail;
                SetText(entry.load_file_, string_view(load.file));
                SetText(entry.load_problem_, string_view(load.problem));

                entry.preferred_band_ = link.preferred_band;
                entry.wanted_ = link.wanted ? 1 : 0;
                entry.wanted_band_ = link.band;
                entry.failures_ = link.failures;
                entry.retry_in_ms_ = link.retry_in_ms;
                SetText(entry.wanted_ssid_, string_view(link.ssid));
            });
        }

        return page.Send();
    }

    int InspectWiFiDriver(const Destination &destination)
    {
        const minstd::optional<WiFiStatusReply> status = AskWiFiStatus();

        if (!status)
        {
            return MANAGEMENT_NOT_RUNNING;
        }

        EntryPage<WiFiStatusReply> page(destination);

        page.Add([&](WiFiStatusReply &entry) { entry = *status; });

        return page.Send();
    }

    int InspectWiFiResult(const Destination &destination)
    {
        EntryPage<WiFiResult> page(destination);

        page.Add([](WiFiResult &entry) { entry = LastWiFiResult(); });

        return page.Send();
    }

    int InspectWiFiNetworks(const Destination &destination)
    {
        EntryPage<WiFiScanEntry> page(destination);

        for (const WiFiScanEntry &network : LastWiFiNetworks())
        {
            if (!page.Add([&](WiFiScanEntry &entry) { entry = network; }))
            {
                break;
            }
        }

        return page.Send();
    }
} // namespace

int Inspect(const task::TaskImpl &task, uint32_t subject, uint64_t first, uint64_t reply, uint64_t length)
{
    if (!task.Grants().Allows(SystemGroup::INSPECT))
    {
        return SYS_NOT_PERMITTED;
    }

    const Destination destination{.first_ = first, .reply_ = reply, .length_ = length};

    switch (subject)
    {
    case INSPECT_SYSTEM:
        return InspectSystem(destination);

    case INSPECT_TASKS:
        return InspectTasks(destination);

    case INSPECT_PROGRAMS:
        return InspectPrograms(destination);

    case INSPECT_GRANTS:
        return InspectGrants(destination);

    case INSPECT_STATISTICS:
        return InspectStatistics(destination);

    case INSPECT_DEVICE_TREE:
        return InspectDeviceTree(destination);

    case INSPECT_TRACED_FRAMES:
        return InspectTracedFrames(destination);

    case INSPECT_WIFI:
        return InspectWiFi(destination);

    case INSPECT_WIFI_DRIVER:
        return InspectWiFiDriver(destination);

    case INSPECT_WIFI_RESULT:
        return InspectWiFiResult(destination);

    case INSPECT_WIFI_NETWORKS:
        return InspectWiFiNetworks(destination);

    default:
        return MANAGEMENT_BAD_REQUEST;
    }
}
