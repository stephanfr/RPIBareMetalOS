// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/rename_command.h"

#include "filesystem/card_volume.h"

#include <format>
#include <string_view>

namespace cli::commands
{
    //  Instantiate static const instances of the individual list commands

    const CLIRenameDirectoryCommand CLIRenameDirectoryCommand::instance;
    const CLIRenameFileCommand CLIRenameFileCommand::instance;

    const CLIRenameCommand CLIRenameCommand::instance;

    void CLIRenameDirectoryCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *current_name = parser.NextToken();
        const char *new_name = parser.NextToken();

        if ((current_name == nullptr) || (new_name == nullptr))
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode renamed = context.current_volume_.RenameDirectory(context.PathTo(minstd::string_view(current_name)), minstd::string_view(new_name));

        if (renamed != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Unable to rename directory '{}' to '{}': {}\n", current_name, new_name, ToString(renamed));
        }
    }

    void CLIRenameFileCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *current_name = parser.NextToken();
        const char *new_name = parser.NextToken();

        if ((current_name == nullptr) || (new_name == nullptr))
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode renamed = context.current_volume_.RenameFile(context.PathTo(minstd::string_view(current_name)), minstd::string_view(new_name));

        if (renamed != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Unable to rename file '{}' to '{}': {}\n", current_name, new_name, ToString(renamed));
        }
    }
} // namespace cli
