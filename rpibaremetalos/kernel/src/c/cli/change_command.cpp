// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/change_command.h"

#include "filesystem/card_volume.h"

#include <format>
#include <string_view>

namespace cli::commands
{
    //  Instantiate static const instances of the individual list commands

    const CLIChangeFilesystemCommand CLIChangeFilesystemCommand::instance;
    const CLIChangeDirectoryCommand CLIChangeDirectoryCommand::instance;

    const CLIChangeCommand CLIChangeCommand::instance;

    //  Command to change the current filesystem

    void CLIChangeFilesystemCommand::ProcessToken(CommandParser &parser,
                                                  CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *new_filesystem = parser.NextToken();

        if (new_filesystem == nullptr)
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        for (uint32_t number = 0; number < MAX_CLI_FILESYSTEMS_TO_LIST; number++)
        {
            const CardVolume volume(number);
            const CardVolume::NameResult name = volume.Name();

            if (!name)
            {
                break;
            }

            if (*name == new_filesystem)
            {
                context.current_volume_ = volume;
                context.current_directory_path_ = "/";
                context << minstd::format(buffer, "Filesystem changed to '{}'\n", *name);
                return;
            }
        }

        context << minstd::format(buffer, "Filesystem {} not found\n", new_filesystem);
    }

    //  Command to change the current directory

    void CLIChangeDirectoryCommand::ProcessToken(CommandParser &parser,
                                                 CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *new_directory = parser.NextToken();

        if (new_directory == nullptr)
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        const auto path = context.PathTo(minstd::string_view(new_directory));

        if (const VolumeResultCode found = context.current_volume_.FindDirectory(path); found != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Directory '{}' not found: {}\n", new_directory, ToString(found));
            return;
        }

        context.current_directory_path_ = path;
    }
} // namespace cli
