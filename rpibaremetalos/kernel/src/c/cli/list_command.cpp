// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/list_command.h"

#include <string.h>

#include "filesystem/card_volume.h"
#include "task/tasks.h"
#include "services/driver_manager.h"
#include "services/stats_db/stats_db.h"

#include <format>
#include <string_view>

namespace cli::commands
{
    //  Instantiate static const instances of the individual list commands

    const CLIListDirectoryCommand CLIListDirectoryCommand::instance;
    const CLIListFilesystemsCommand CLIListFilesystemsCommand::instance;
    const CLIListTasksCommand CLIListTasksCommand::instance;
    const CLIListStatisticsCommand CLIListStatisticsCommand::instance;
    const CLIListDriversCommand CLIListDriversCommand::instance;

    //  Now for the parent command

    const CLIListCommand CLIListCommand::instance;

    namespace
    {
        minstd::fixed_string<8> AttributesString(uint32_t attributes)
        {
            static constexpr char LETTERS[] = {'R', 'H', 'S', 'L', 'D', 'A'};    //  FAT's, from bit 0

            minstd::fixed_string<8> text;

            for (uint32_t bit = 0; bit < sizeof(LETTERS); bit++)
            {
                text.push_back(((attributes >> bit) & 1) != 0 ? LETTERS[bit] : '.');
            }

            return text;
        }

        minstd::string_view Extension(minstd::string_view name)
        {
            for (size_t i = name.length(); i > 1; i--)
            {
                if (name[i - 1] == '.')
                {
                    return name.substr(i);
                }
            }

            return {};
        }
    }

    //  Command to list the contents of a directory

    void CLIListDirectoryCommand::ProcessToken(CommandParser &parser,
                                               CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *additional_path = parser.NextToken();
        const minstd::fixed_string<MAX_FILESYSTEM_PATH_LENGTH> path = (additional_path == nullptr) ? context.current_directory_path_ : context.PathTo(minstd::string_view(additional_path));

        if (const VolumeResultCode found = context.current_volume_.FindDirectory(path); found != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Error getting directory listing: {}\n", ToString(found));
            return;
        }

        context.output_stream_ << "Directory Listing for " << path << "\n";

        const VolumeResultCode visited = context.current_volume_.VisitDirectory(path, [&buffer, &context](const VolumeEntry &entry)
        {
            context << minstd::format(buffer, "{} {:<9} {} {}\n", AttributesString(entry.attributes_), entry.size_, entry.name_, Extension(entry.name_));
        });

        if (visited != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Error visiting directory listing: {}\n", ToString(visited));
        }
    }

    //  Command to list the SD card's filesystems

    void CLIListFilesystemsCommand::ProcessToken(CommandParser &parser,
                                                 CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        for (uint32_t number = 0; number < MAX_CLI_FILESYSTEMS_TO_LIST; number++)
        {
            const CardVolume::NameResult name = CardVolume(number).Name();

            if (name)
            {
                context << minstd::format(buffer, "Filesystem: '{}'\n", *name);
                continue;
            }

            if ((number == 0) || (name.error() != VolumeResultCode::NO_SUCH_VOLUME))
            {
                context << minstd::format(buffer, "No filesystems available: {}\n", ToString(name.error()));
            }

            return;
        }
    }

    //  Command to list tasks

    void CLIListTasksCommand::ProcessToken(CommandParser &parser,
                                           CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        char uuid_buffer[UUID::UUID_STRING_BUFFER_SIZE];

        //  Check for extra arguments

        bool print_uuids = false;
        bool include_zombies = true;

        const char *next_token = parser.NextToken();

        while (next_token != nullptr)
        {
            if (strncmp(next_token, "-uuid", 16) == 0)
            {
                print_uuids = true;
            }
            else if (strncmp(next_token, "-nz", 16) == 0)
            {
                include_zombies = false;
            }
            else
            {
                context.output_stream_ << "Unknown argument: " << next_token << "\n";
            }

            next_token = parser.NextToken();
        }

        //  List all the tasks with the visitor callback

        context.output_stream_ << "Tasks:\n";

        auto callback = [&](const task::Task &task) -> task::TaskListVisitorCallbackStatus
        {
            if (!include_zombies && (task.State() == task::Task::ExecutionState::ZOMBIE))
            {
                return task::TaskListVisitorCallbackStatus::NEXT;
            }

            const bool waiting = (task.State() == task::Task::ExecutionState::WAITING);
            const char *wait_open = waiting ? " (" : "";
            const char *wait_reason = waiting ? ToString(task.CurrentWaitReason()) : "";
            const char *wait_close = waiting ? ")" : "";

            if (print_uuids)
            {
                context.output_stream_ << minstd::format(buffer, "{} {:<32} {} {} {} {}{}{}{}\n", task.ID().ToString(uuid_buffer), task.Name(), task.CurrentCore(), task.TimeslicesGranted(), task.Runtime().count() / 1000UL, ToString(task.State()), wait_open, wait_reason, wait_close);
            }
            else
            {
                context.output_stream_ << minstd::format(buffer, "{:<32} {} {} {} {}{}{}{}\n", task.Name(), task.CurrentCore(), task.TimeslicesGranted(), task.Runtime().count() / 1000UL, ToString(task.State()), wait_open, wait_reason, wait_close);
            }

            return task::TaskListVisitorCallbackStatus::NEXT;
        };

        task::GetTaskManager().VisitTaskList(callback);
    }

    void CLIListDriversCommand::ProcessToken(CommandParser &parser,
                                             CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        context.output_stream_ << "Driver           State             Version  Process  Starts  Exits  Kills  Swaps  Rollbacks  Last restart delay (ms)\n";

        for (uint32_t id = 0; id < static_cast<uint32_t>(DriverId::COUNT); id++)
        {
            const DriverStatus status = GetDriverStatus(static_cast<DriverId>(id));

            context.output_stream_ << minstd::format(buffer, "{:<16} {:<17} {:>7}  {:>7}  {:>6}  {:>5}  {:>5}  {:>5}  {:>9}  {:>7}\n", status.name, ToString(status.state),
                                                     status.version, status.process_id, status.starts, status.exits, status.kills, status.swaps,
                                                     status.rollbacks, status.last_restart_delay_ms);
        }
    }

    void CLIListStatisticsCommand::ProcessToken(CommandParser &parser,
                                                CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        if (parser.NextToken() != nullptr)
        {
            context.output_stream_ << "list statistics takes no arguments\n";
            return;
        }

        const system_stats::SystemStatisticsDB &db = system_stats::GetSystemStatisticsDB();

        context.output_stream_ << minstd::format(buffer, "Statistics: {} registered\n", db.Size());
        context.output_stream_ << minstd::format(buffer, "{:>7} {:>5} {:<9} {:<57} {}\n", "process", "id", "kind", "group.name", "value");

        //  Printed from inside ForEach(): this is a diagnostic, and the only cost is that a service's statistics
        //      removed meanwhile are freed once the listing ends instead of at once.

        db.ForEach([&](const system_stats::SystemStatistic &stat)
        {
            minstd::fixed_string<system_stats::SystemStatistic::GROUP_MAX + system_stats::SystemStatistic::NAME_MAX + 2> group_and_name(stat.Group());

            group_and_name += ".";
            group_and_name += stat.Name();

            const system_stats::ArrayStatisticView *array = stat.As<system_stats::ArrayStatisticView>();

            if (array != nullptr)
            {
                //  One line per element: group.name[index].

                for (uint32_t index = 0; index < array->Count(); index++)
                {
                    minstd::fixed_string<system_stats::SystemStatistic::GROUP_MAX + system_stats::SystemStatistic::NAME_MAX + 8> indexed(group_and_name);

                    indexed += minstd::format(buffer, "[{}]", index);

                    context.output_stream_ << minstd::format(buffer, "{:>7} {:>5} {:<9} {:<57} {}\n", stat.ProcessId(), stat.id(), system_stats::ToString(stat.Kind()), indexed, *array->GetValue<int64_t>(index));
                }
            }
            else if (const auto value = stat.GetValue<int64_t>(); value.Successful())
            {
                context.output_stream_ << minstd::format(buffer, "{:>7} {:>5} {:<9} {:<57} {}\n", stat.ProcessId(), stat.id(), system_stats::ToString(stat.Kind()), group_and_name, *value);
            }
            else
            {
                context.output_stream_ << minstd::format(buffer, "{:>7} {:>5} {:<9} {:<57} -\n", stat.ProcessId(), stat.id(), system_stats::ToString(stat.Kind()), group_and_name);
            }

            return system_stats::SystemStatisticsDB::VisitAction::CONTINUE;
        });
    }
} // namespace cli
