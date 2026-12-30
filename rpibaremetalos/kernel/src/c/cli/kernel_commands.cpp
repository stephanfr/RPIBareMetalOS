// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/kernel_commands.h"

#include <fixed_string>
#include <iostream>

#include "cli/test_command.h"
#include "cli/usb_command.h"

#include "devices/std_streams.h"
#include "task/request_task.h"
#include "task/tasks.h"
#include "uapi/management.h"

namespace cli
{
    //  Declare the CLI Root

    class CLIRoot : public CLIParentCommand<2>
    {
    public:
        static const CLIRoot instance;

        CLIRoot()
            : CLIParentCommand("", {commands::CLITestCommand::instance,
                                    commands::CLIUsbCommand::instance})
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override
        {
            const char *token = parser.CurrentToken();

            for (size_t i = 0; i < NUM_CHILDREN; i++)
            {
                if (children_[i].get().MatchesToken(token))
                {
                    return children_[i].get().ProcessToken(parser, context);
                }
            }

            context << "Unrecognized token: " << token << "\n";
        };
    };

    const CLIRoot CLIRoot::instance;

    namespace
    {
        static_assert(MANAGEMENT_COMMAND_MAX <= MAX_CLI_COMMAND_LENGTH, "the parser takes any command a program can send");

        using CommandText = minstd::fixed_string<MANAGEMENT_COMMAND_MAX>;

        class KernelCommandTask final : public task::RequestTask<CommandText>
        {
        private:
            CommandParser parser_;

            void Perform(CommandText &text) override
            {
                if (parser_.ParseLine(text) == nullptr)
                {
                    return;
                }

                minstd::character_ostream<char, unsigned int> output(*stdout);
                CLISessionContext context(output);

                CLIRoot::instance.ProcessToken(parser_, context);
            }
        };

        KernelCommandTask command_task;
    } // namespace

    bool StartKernelCommands()
    {
        return task::GetTaskManager().ForkKernelTask(&command_task, "Kernel CLI").Successful();
    }

    bool StartKernelCommand(minstd::string_view text, const UUID &starter)
    {
        return command_task.Start(CommandText(text.data(), text.length()), starter);
    }

    bool KernelCommandRunning(const UUID &asker)
    {
        return command_task.Running(asker);
    }

} // namespace cli
