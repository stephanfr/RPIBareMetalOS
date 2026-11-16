// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "command_dispatcher.h"

namespace cli::commands
{
    //  wifi start [COUNTRY]       starts the driver; the kernel loads the firmware from the boot partition
    //  wifi stop
    //  wifi status
    //  wifi scan [SSID]           the networks in range, strongest first; with an SSID, a hidden one of that name too
    //  wifi join SSID [PASSPHRASE]    an open network, or WPA2-PSK with a passphrase; joined again until `wifi leave`
    //  wifi leave

    class CLIWiFiCommand : public CLICommandExecutor
    {
    public:
        static const CLIWiFiCommand instance;

        CLIWiFiCommand()
            : CLICommandExecutor("wifi")
        {
        }

        void ProcessToken(CommandParser &parser,
                          CLISessionContext &context) const override;
    };
} // namespace cli::commands
