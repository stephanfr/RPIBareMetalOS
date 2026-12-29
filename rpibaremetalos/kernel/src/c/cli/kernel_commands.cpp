// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/kernel_commands.h"

#include <fixed_string>
#include <iostream>

#include "cli/change_command.h"
#include "cli/create_command.h"
#include "cli/delete_command.h"
#include "cli/driver_command.h"
#include "cli/hypervisor_command.h"
#include "cli/list_command.h"
#include "cli/net_command.h"
#include "cli/rename_command.h"
#include "cli/show_command.h"
#include "cli/test_command.h"
#include "cli/usb_command.h"
#include "cli/wifi_command.h"

#include "devices/std_streams.h"
#include "synchronization.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/runnable.h"
#include "task/tasks.h"
#include "task/wait_queue.h"
#include "uapi/management.h"

namespace cli
{
    //  Declare the CLI Root

    class CLIRoot : public CLIParentCommand<14>
    {
    public:
        static const CLIRoot instance;

        CLIRoot()
            : CLIParentCommand("", {commands::CLIListCommand::instance,
                                    commands::CLIShowCommand::instance,
                                    commands::CLIChangeCommand::instance,
                                    commands::CLICreateCommand::instance,
                                    commands::CLIDeleteCommand::instance,
                                    commands::CLIRenameCommand::instance,
                                    commands::CLITestCommand::instance,
                                    commands::CLIHypervisorCommand::instance,
                                    commands::CLIDriverCommand::instance,
                                    commands::CLINetCommand::instance,
                                    commands::CLIPingCommand::instance,
                                    commands::CLINslookupCommand::instance,
                                    commands::CLIWiFiCommand::instance,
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

        class KernelCommandTask : public Runnable
        {
        public:
            bool Start(minstd::string_view text, const UUID &starter)
            {
                {
                    Guard guard(lock_);

                    if (running_)
                    {
                        return false;
                    }

                    running_ = true;
                    asker_ = starter;
                    first_token_ = parser_.ParseLine(text);
                }

                doorbell_.Ring();

                return true;
            }

            bool Running(const UUID &asker)
            {
                Guard guard(lock_);

                if (running_)
                {
                    asker_ = asker;
                }

                return running_;
            }

            void Run() override
            {
                minstd::character_ostream<char, unsigned int> output(*stdout);
                CLISessionContext context(output, CardVolume(FILESYSTEM_BOOT_VOLUME), minstd::fixed_string<>("/"));

                for (;;)
                {
                    doorbell_.Wait(task::WaitReason::EVENT);

                    if (!Started())
                    {
                        continue;
                    }

                    if (first_token_ != nullptr)
                    {
                        CLIRoot::instance.ProcessToken(parser_, context);
                    }

                    RaiseProcessEvents(Finish(), EVENT_COMMAND_FINISHED);
                }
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

            task::IODoorbell doorbell_;

            SpinLock lock_;
            bool running_ = false;
            UUID asker_;

            //  The task's while running_.

            CommandParser parser_;
            const char *first_token_ = nullptr;

            bool Started()
            {
                Guard guard(lock_);

                return running_;
            }

            UUID Finish()
            {
                Guard guard(lock_);

                running_ = false;

                return asker_;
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
        return command_task.Start(text, starter);
    }

    bool KernelCommandRunning(const UUID &asker)
    {
        return command_task.Running(asker);
    }

} // namespace cli
