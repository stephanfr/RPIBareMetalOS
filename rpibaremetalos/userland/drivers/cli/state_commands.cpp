// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The commands that show the kernel's state.

#include <chrono>
#include <format>

#include "commands.h"
#include "inspect.h"
#include "utility/timespan_format.h"

namespace
{
    using cli::CommandParser;
    using minstd::string_view;

    constexpr string_view NO_ANSWER = "The kernel did not give its state\n";
} // namespace

void ListTasks(CommandParser &parser, Session &session)
{
    line_buffer line;
    bool show_ids = false;
    bool show_exited = true;

    for (const char *token = parser.NextToken(); token != nullptr; token = parser.NextToken())
    {
        const string_view option(token);

        if (option == "-uuid")
        {
            show_ids = true;
        }
        else if (option == "-nz")
        {
            show_exited = false;
        }
        else
        {
            session << "Unknown argument: " << option << "\n";
        }
    }

    session << "Tasks:\n";

    const bool listed = InspectEach<TaskInformation>(INSPECT_TASKS, [&](const TaskInformation &task)
    {
        if (!show_exited && ((task.flags_ & TASK_INFORMATION_EXITED) != 0))
        {
            return;
        }

        const string_view waits_for = TextOf(task.waits_for_);
        const bool waits = !waits_for.empty();

        session << minstd::format(line, "{}{}{:<32} {} {} {} {}{}{}{}\n", show_ids ? TextOf(task.id_) : string_view(), show_ids ? " " : "", TextOf(task.name_), task.core_,
                                  task.timeslices_, task.runtime_us_ / 1000, TextOf(task.state_), waits ? " (" : "", waits_for, waits ? ")" : "");
    });

    if (!listed)
    {
        session << NO_ANSWER;
    }
}

void ListStatistics(CommandParser &parser, Session &session)
{
    line_buffer line;

    if (parser.NextToken() != nullptr)
    {
        session << "list statistics takes no arguments\n";
        return;
    }

    uint32_t registered = 0;

    const bool counted = InspectEach<StatisticInformation>(INSPECT_STATISTICS, [&registered](const StatisticInformation &statistic)
    {
        registered += (statistic.index_ == 0) ? 1 : 0;
    });

    session << minstd::format(line, "Statistics: {} registered\n", registered);
    session << minstd::format(line, "{:>7} {:>5} {:<9} {:<57} {}\n", "process", "id", "kind", "group.name", "value");

    const bool listed = InspectEach<StatisticInformation>(INSPECT_STATISTICS, [&](const StatisticInformation &statistic)
    {
        minstd::fixed_string<96> name;
        minstd::fixed_string<24> value;

        minstd::format(name, "{}.{}", TextOf(statistic.group_), TextOf(statistic.name_));

        if ((statistic.flags_ & STATISTIC_INFORMATION_ELEMENT) != 0)
        {
            minstd::fixed_string<16> index;

            name += minstd::format(index, "[{}]", statistic.index_);
        }

        if ((statistic.flags_ & STATISTIC_INFORMATION_VALUE) != 0)
        {
            minstd::format(value, "{}", statistic.value_);
        }
        else
        {
            value = "-";
        }

        session << minstd::format(line, "{:>7} {:>5} {:<9} {:<57} {}\n", statistic.process_id_, statistic.id_, TextOf(statistic.kind_), name, value);
    });

    if (!counted || !listed)
    {
        session << NO_ANSWER;
    }
}

void ShowDiagnostics(CommandParser &, Session &session)
{
    line_buffer line;

    const auto system = InspectSystem();

    if (!system)
    {
        session << NO_ANSWER;
        return;
    }

    session << "Board Info: \n";
    session << minstd::format(line, "RPI Version: {}\n", TextOf(system->board_));
    session << minstd::format(line, "Host: {}\n", TextOf(system->host_));
    session << minstd::format(line, "Board Model: {}\n", system->board_model_);
    session << minstd::format(line, "Board Revision: {:#010x} : {}\n", system->board_revision_, TextOf(system->board_revision_text_));
    session << minstd::format(line, "Board Serial Number: {}\n", system->board_serial_number_);
    session << minstd::format(line, "Board MAC Address:  {}\n", TextOf(system->mac_address_));

    session << "\nException Level Info:\n";
    session << minstd::format(line, "Kernel Exception Level: {}\n", system->kernel_exception_level_);

    session << "\nEL3 Info:\n";
    session << minstd::format(line, "PSCI Version: {:#010x}\n", system->psci_version_);

    if (system->supervisor_version_ > 0)
    {
        session << minstd::format(line, "Supervisor Version: {}\n", system->supervisor_version_);
        session << minstd::format(line, "Supervisor PM Base: {:#x}\n", system->supervisor_power_base_);
    }
    else
    {
        session << minstd::format(line, "Supervisor Version: not reported ({}) - not this build's supervisor\n", system->supervisor_version_);
    }

    session << minstd::format(line, "PSCI SYSTEM_RESET supported: {}\n", (system->supervisor_can_reset_ != 0) ? "yes" : "no");

    char uptime[32]{};

    utility::FormatTimespan(minstd::chrono::microseconds(system->uptime_us_), uptime, sizeof(uptime));

    session << "\nTimer Info:\n";
    session << minstd::format(line, "Counter Frequency (cntfrq_el0): {} Hz ({} ticks/ms)\n", system->counter_frequency_, system->counter_frequency_ / 1000);
    session << minstd::format(line, "Uptime: {}\n", TextOf(uptime));

    session << "\nMemory Info:\n";
    session << minstd::format(line, "Memory Base Address {:#010x}\n", system->memory_base_);
    session << minstd::format(line, "Free Pages: {} of {}\n", system->free_pages_, system->pages_);
    session << minstd::format(line, "VideoCore Memory (mailbox): base {:#010x} size {:#010x}\n", system->videocore_base_, system->videocore_size_);

    if (system->videocore_aperture_size_ != 0)
    {
        session << minstd::format(line, "VideoCore Memory (cmdline): base {:#010x} size {:#010x}\n", system->videocore_aperture_base_, system->videocore_aperture_size_);
    }
    else
    {
        session << "VideoCore Memory (cmdline): not supplied\n";
    }

    for (const MemoryRegionInformation &region : system->regions_)
    {
        session << minstd::format(line, "{}: {:#x} to {:#x}\n", TextOf(region.name_), region.start_, region.end_);
    }

    session << "\nKernel Command Line: " << TextOf(system->command_line_) << "\n";

    session << "\nIO Mapping:\n";
    session << minstd::format(line, "STDOUT mapped to: {}\n", TextOf(system->console_));

    session << "\nCore Status:\n";
    session << minstd::format(line, "Cores Available: {}\n", system->cores_);

    for (uint32_t core = 0; (core < system->cores_) && (core < INSPECTION_CORES); core++)
    {
        session << minstd::format(line, "  Core {}: {}\n", core, TextOf(system->core_states_[core]));
    }

    session << "\n\n";
}
