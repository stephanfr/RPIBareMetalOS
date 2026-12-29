// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "cli/command_dispatcher.h"

namespace cli::commands
{
    class CLITestSchedulingCommand : public CLICommandExecutor
    {
    public:
        static const CLITestSchedulingCommand instance;

        CLITestSchedulingCommand()
            : CLICommandExecutor("scheduling")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    class CLITestForkingCommand : public CLICommandExecutor
    {
    public:
        static const CLITestForkingCommand instance;

        CLITestForkingCommand()
            : CLICommandExecutor("forking")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    class CLITestFairnessCommand : public CLICommandExecutor
    {
    public:
        static const CLITestFairnessCommand instance;

        CLITestFairnessCommand()
            : CLICommandExecutor("fairness")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    class CLITestTaskCommand : public CLICommandExecutor
    {
    public:
        static const CLITestTaskCommand instance;

        CLITestTaskCommand()
            : CLICommandExecutor("task")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };
        
    class CLITestMemoryCommand : public CLICommandExecutor
    {
    public:
        static const CLITestMemoryCommand instance;

        CLITestMemoryCommand()
            : CLICommandExecutor("memory")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    class CLITestMemorySoakCommand : public CLICommandExecutor
    {
    public:
        static const CLITestMemorySoakCommand instance;

        CLITestMemorySoakCommand()
            : CLICommandExecutor("memorysoak")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    class CLITestAddressSpaceCommand : public CLICommandExecutor
    {
    public:
        static const CLITestAddressSpaceCommand instance;

        CLITestAddressSpaceCommand()
            : CLICommandExecutor("addrspace")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestUserTaskCommand : public CLICommandExecutor
    {
    public:
        static const CLITestUserTaskCommand instance;

        CLITestUserTaskCommand()
            : CLICommandExecutor("usertask")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestSoakCommand : public CLICommandExecutor
    {
    public:
        static const CLITestSoakCommand instance;

        CLITestSoakCommand()
            : CLICommandExecutor("soak")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestSleepCommand : public CLICommandExecutor
    {
    public:
        static const CLITestSleepCommand instance;

        CLITestSleepCommand()
            : CLICommandExecutor("sleep")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestWaitCommand : public CLICommandExecutor
    {
    public:
        static const CLITestWaitCommand instance;

        CLITestWaitCommand()
            : CLICommandExecutor("wait")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestMutexCommand : public CLICommandExecutor
    {
    public:
        static const CLITestMutexCommand instance;

        CLITestMutexCommand()
            : CLICommandExecutor("mutex")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestHypervisorCommand : public CLICommandExecutor
    {
    public:
        static const CLITestHypervisorCommand instance;

        CLITestHypervisorCommand()
            : CLICommandExecutor("hypervisor")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestStage2Command : public CLICommandExecutor
    {
    public:
        static const CLITestStage2Command instance;

        CLITestStage2Command()
            : CLICommandExecutor("stage2")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestDriversCommand : public CLICommandExecutor
    {
    public:
        static const CLITestDriversCommand instance;

        CLITestDriversCommand()
            : CLICommandExecutor("drivers")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test netservice: the network service's sockets, from the kernel and from hello.bin, over the test NIC
    //      (kernel/src/c/cli/test_netservice_command.cpp)

    class CLITestNetServiceCommand : public CLICommandExecutor
    {
    public:
        static const CLITestNetServiceCommand instance;

        CLITestNetServiceCommand()
            : CLICommandExecutor("netservice")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test net: the packet rings, through the test NIC driver (kernel/src/c/cli/test_net_command.cpp)

    class CLITestNetCommand : public CLICommandExecutor
    {
    public:
        static const CLITestNetCommand instance;

        CLITestNetCommand()
            : CLICommandExecutor("net")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test wifi [PEER] [NAME]: the joined network, on hardware (kernel/src/c/cli/test_wifi_command.cpp)

    class CLITestWiFiCommand : public CLICommandExecutor
    {
    public:
        static const CLITestWiFiCommand instance;

        CLITestWiFiCommand()
            : CLICommandExecutor("wifi")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test fpsimd: FP/SIMD registers across tasks, interrupts and kernel sections (kernel/src/c/cli/test_fpsimd_command.cpp)

    class CLITestFPSIMDCommand : public CLICommandExecutor
    {
    public:
        static const CLITestFPSIMDCommand instance;

        CLITestFPSIMDCommand()
            : CLICommandExecutor("fpsimd")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test signature: SHA-512 and Ed25519, and how long they take here (kernel/src/c/cli/test_signature_command.cpp)

    class CLITestSignatureCommand : public CLICommandExecutor
    {
    public:
        static const CLITestSignatureCommand instance;

        CLITestSignatureCommand()
            : CLICommandExecutor("signature")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test mailbox: how long the VideoCore takes to answer a property message

    class CLITestMailboxCommand : public CLICommandExecutor
    {
    public:
        static const CLITestMailboxCommand instance;

        CLITestMailboxCommand()
            : CLICommandExecutor("mailbox")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test wxn: kernel code is read-only and kernel data never executes, on every core

    class CLITestWXNCommand : public CLICommandExecutor
    {
    public:
        static const CLITestWXNCommand instance;

        CLITestWXNCommand()
            : CLICommandExecutor("wxn")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test filesystem: the filesystem service (kernel/src/c/cli/test_filesystem_command.cpp)

    class CLITestFilesystemCommand : public CLICommandExecutor
    {
    public:
        static const CLITestFilesystemCommand instance;

        CLITestFilesystemCommand()
            : CLICommandExecutor("filesystem")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    //  test cli: the command line at EL0 (kernel/src/c/cli/test_cli_command.cpp)

    class CLITestCLICommand : public CLICommandExecutor
    {
    public:
        static const CLITestCLICommand instance;

        CLITestCLICommand()
            : CLICommandExecutor("cli")
        {
        }

        void ProcessToken(CommandParser &parser, CLISessionContext &context) const override;
    };

    class CLITestCommand : public CLIParentCommand<24>
    {
    public:
        static const CLITestCommand instance;

        CLITestCommand()
            : CLIParentCommand("test", {CLITestSchedulingCommand::instance,
                                        CLITestForkingCommand::instance,
                                        CLITestFairnessCommand::instance,
                                        CLITestTaskCommand::instance,
                                        CLITestMemoryCommand::instance,
                                        CLITestMemorySoakCommand::instance,
                                        CLITestAddressSpaceCommand::instance,
                                        CLITestUserTaskCommand::instance,
                                        CLITestSoakCommand::instance,
                                        CLITestSleepCommand::instance,
                                        CLITestWaitCommand::instance,
                                        CLITestMutexCommand::instance,
                                        CLITestHypervisorCommand::instance,
                                        CLITestStage2Command::instance,
                                        CLITestDriversCommand::instance,
                                        CLITestNetCommand::instance,
                                        CLITestNetServiceCommand::instance,
                                        CLITestWiFiCommand::instance,
                                        CLITestFPSIMDCommand::instance,
                                        CLITestSignatureCommand::instance,
                                        CLITestMailboxCommand::instance,
                                        CLITestWXNCommand::instance,
                                        CLITestFilesystemCommand::instance,
                                        CLITestCLICommand::instance})
        {
        }
    };

} // namespace cli::commands
