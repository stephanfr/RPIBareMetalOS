// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "command_dispatcher.h"

namespace cli::commands
{
    //  usb list                            the devices the USB driver has enumerated
    //  usb capacity                        the first mass-storage device's size
    //  usb read <lba> <count>              reads its blocks and says whether every byte is the same
    //  usb write <lba> <count> <pattern>   fills its blocks with one byte, given in hex

    class CLIUsbCommand : public CLICommandExecutor
    {
    public:
        static const CLIUsbCommand instance;

        CLIUsbCommand()
            : CLICommandExecutor("usb")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };
} // namespace cli::commands
