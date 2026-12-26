// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/list_command.h"

#include <string.h>

#include "os_entity.h"

#include "filesystem/filesystems.h"
#include "task/tasks.h"
#include "services/driver_manager.h"
#include "services/stats_db/stats_db.h"

#include <format>
#include <list>
#include <__memory_resource/monotonic_buffer_resource.h>
#include <__memory_resource/polymorphic_allocator.h>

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

    //  Command to list the contents of a directory

    void CLIListDirectoryCommand::ProcessToken(CommandParser &parser,
                                               CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        //  Insure the filesystem is still mounted

        auto filesystem_entity = GetOSEntityRegistry().GetEntityById(context.current_filesystem_id_);

        if (filesystem_entity.Failed())
        {
            context.output_stream_ << "Filesystem not available\n";
            return;
        }

        auto &filesystem = static_cast<filesystems::Filesystem &>(filesystem_entity);

        //  Add any additional paths to the current directory path

        minstd::fixed_string<MAX_FILESYSTEM_PATH_LENGTH> directory_absolute_path = context.current_directory_path_;

        const char *additional_path = parser.NextToken();

        if (additional_path != nullptr)
        {
            //  At the root the path already ends in its separator.

            if ((directory_absolute_path.size() == 0) || (directory_absolute_path[directory_absolute_path.size() - 1] != '/'))
            {
                directory_absolute_path += "/";
            }

            directory_absolute_path += additional_path;
        }

        //  Get the directory

        auto directory = filesystem.GetDirectory(directory_absolute_path);

        if (directory.Successful())
        {
            //  List the contents of the directory with the visitor callback

            context.output_stream_ << "Directory Listing for " << directory_absolute_path << "\n";

            auto callback = [&buffer, &context](const filesystems::FilesystemDirectoryEntry &directory_entry) -> filesystems::FilesystemDirectoryVisitorCallbackStatus
            {
                context.output_stream_ << minstd::format(buffer, "{} {:<9} {} {}\n", directory_entry.AttributesString(), directory_entry.Size(), directory_entry.Name(), directory_entry.Extension());
                return filesystems::FilesystemDirectoryVisitorCallbackStatus::NEXT;
            };

            auto visit_directory_result = directory->VisitDirectory(callback);

            if (visit_directory_result != filesystems::FilesystemResultCodes::SUCCESS)
            {
                context.output_stream_ << "Error visiting directory listing.\n";
            }
        }
        else
        {
            context.output_stream_ << "Error getting directory listing.\n";
        }
    }

    //  Command to list the filesystem currently mounted

    void CLIListFilesystemsCommand::ProcessToken(CommandParser &parser,
                                                 CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        //  Get the list of filesystems

        using uuid_node_type = minstd::list<UUID>::node_type;
        alignas(uuid_node_type) uint8_t uuid_list_buffer[sizeof(uuid_node_type) * MAX_CLI_FILESYSTEMS_TO_LIST + alignof(uuid_node_type) * MAX_CLI_FILESYSTEMS_TO_LIST];
        minstd::pmr::monotonic_buffer_resource uuid_list_resource(uuid_list_buffer, sizeof(uuid_list_buffer), nullptr);
        minstd::pmr::polymorphic_allocator<uuid_node_type> uuid_list_allocator(&uuid_list_resource);
        minstd::list<UUID> filesystem_ids(uuid_list_allocator);

        GetOSEntityRegistry().FindEntitiesByType(OSEntityTypes::FILESYSTEM, filesystem_ids);

        if (filesystem_ids.empty())
        {
            context.output_stream_ << "No filesystems available\n";
            return;
        }

        //  Iterate through the filesystems and list them

        for (const auto &filesystem_id : filesystem_ids)
        {
            auto filesystem_entity = GetOSEntityRegistry().GetEntityById(filesystem_id);

            if (filesystem_entity.Successful())
            {
                auto &filesystem = static_cast<filesystems::Filesystem &>(filesystem_entity);

                context.output_stream_ << minstd::format(buffer, "Filesystem: '{}'('{}')\n", filesystem.Name(), filesystem.Alias());
            }
            else
            {
                context.output_stream_ << "Error getting filesystem\n";
            }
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

        context.task_manager_.VisitTaskList(callback);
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
