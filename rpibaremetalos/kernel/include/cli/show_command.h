// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "command_dispatcher.h"

namespace cli::commands
{
    class CLIShowDiagnosticsCommand : public CLICommandExecutor
    {
    public:
        static const CLIShowDiagnosticsCommand instance;

        CLIShowDiagnosticsCommand()
            : CLICommandExecutor("diagnostics")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    //  show devicetree [path]: a node of the device tree the firmware passed, its properties and its children's names.
    //      The path may start with an alias; the default is the root.

    class CLIShowDeviceTreeCommand : public CLICommandExecutor
    {
    public:
        static const CLIShowDeviceTreeCommand instance;

        CLIShowDeviceTreeCommand()
            : CLICommandExecutor("devicetree")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };

    class CLIShowCommand : public CLIParentCommand<2>
    {
    public:
        static const CLIShowCommand instance;

        CLIShowCommand()
            : CLIParentCommand("show", {CLIShowDiagnosticsCommand::instance, CLIShowDeviceTreeCommand::instance})
        {
        }
    };

} // namespace cli
