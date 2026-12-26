// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/delete_command.h"

#include "filesystem/card_volume.h"

#include <format>
#include <string_view>

namespace cli::commands
{
    //  Instantiate static const instances of the individual list commands

    const CLIDeleteDirectoryCommand CLIDeleteDirectoryCommand::instance;
    const CLIDeleteFileCommand CLIDeleteFileCommand::instance;

    const CLIDeleteCommand CLIDeleteCommand::instance;

    void CLIDeleteDirectoryCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode deleted = context.current_volume_.DeleteDirectory(context.PathTo(minstd::string_view(name)));

        if (deleted != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Unable to delete directory '{}': {}\n", name, ToString(deleted));
        }
    }

    void CLIDeleteFileCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode deleted = context.current_volume_.DeleteFile(context.PathTo(minstd::string_view(name)));

        if (deleted != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Unable to delete file '{}': {}\n", name, ToString(deleted));
        }
    }
} // namespace cli
