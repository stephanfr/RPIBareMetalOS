// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "command_dispatcher.h"

namespace cli::commands
{
    //  driver swap NAME [drop-state]: replaces a running driver with the one in its file in /drivers on the boot partition.

    class CLIDriverSwapCommand : public CLICommandExecutor
    {
    public:
        static const CLIDriverSwapCommand instance;

        CLIDriverSwapCommand()
            : CLICommandExecutor("swap")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    class CLIDriverCommand : public CLIParentCommand<1>
    {
    public:
        static const CLIDriverCommand instance;

        CLIDriverCommand()
            : CLIParentCommand("driver", {CLIDriverSwapCommand::instance})
        {
        }
    };
} // namespace cli::commands
