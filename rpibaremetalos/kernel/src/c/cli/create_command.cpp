// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/create_command.h"

#include "filesystem/card_volume.h"

#include <format>
#include <string_view>

namespace cli::commands
{
    //  Instantiate static const instances of the individual list commands

    const CLICreateDirectoryCommand CLICreateDirectoryCommand::instance;
    const CLICreateFileCommand CLICreateFileCommand::instance;

    const CLICreateCommand CLICreateCommand::instance;

    void CLICreateDirectoryCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode created = context.current_volume_.CreateDirectory(context.PathTo(minstd::string_view(name)));

        if (created != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Unable to create directory '{}': {}\n", name, ToString(created));
        }
    }

    void CLICreateFileCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            context.output_stream_ << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode created = context.current_volume_.CreateFile(context.PathTo(minstd::string_view(name)));

        if (created != VolumeResultCode::SUCCESS)
        {
            context << minstd::format(buffer, "Unable to create file '{}': {}\n", name, ToString(created));
        }
    }
} // namespace cli
