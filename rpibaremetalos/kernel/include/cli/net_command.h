// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "command_dispatcher.h"

namespace cli::commands
{
    //  net                                             interfaces, leases, neighbours and counters
    //  net up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]]
    //  net dhcp INTERFACE
    //  net down INTERFACE                              releases a DHCP lease

    class CLINetCommand : public CLICommandExecutor
    {
    public:
        static const CLINetCommand instance;

        CLINetCommand()
            : CLICommandExecutor("net")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    //  ping ADDRESS|NAME [COUNT]

    class CLIPingCommand : public CLICommandExecutor
    {
    public:
        static const CLIPingCommand instance;

        CLIPingCommand()
            : CLICommandExecutor("ping")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    //  nslookup NAME

    class CLINslookupCommand : public CLICommandExecutor
    {
    public:
        static const CLINslookupCommand instance;

        CLINslookupCommand()
            : CLICommandExecutor("nslookup")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };
} // namespace cli::commands
