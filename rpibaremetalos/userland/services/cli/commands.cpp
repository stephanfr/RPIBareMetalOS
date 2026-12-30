// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "commands.h"

namespace
{
    using minstd::string_view;

    typedef struct Command
    {
        string_view verb_;
        string_view noun_;              //  empty: the command takes what follows the verb itself
        void (*run_)(cli::CommandParser &parser, Session &session);
    } Command;

    constexpr Command COMMANDS[] = {
        {"change", "directory", ChangeDirectory},
        {"change", "filesystem", ChangeFilesystem},
        {"create", "directory", CreateDirectory},
        {"create", "file", CreateFile},
        {"delete", "directory", DeleteDirectory},
        {"delete", "file", DeleteFile},
        {"driver", "swap", SwapDriver},
        {"hypervisor", "update", UpdateHypervisor},
        {"hypervisor", "version", HypervisorVersion},
        {"list", "directory", ListDirectory},
        {"list", "drivers", ListDrivers},
        {"list", "filesystems", ListFilesystems},
        {"list", "services", ListServices},
        {"list", "statistics", ListStatistics},
        {"list", "tasks", ListTasks},
        {"net", "", Net},
        {"nslookup", "", Nslookup},
        {"ping", "", PingHost},
        {"rename", "directory", RenameDirectory},
        {"rename", "file", RenameFile},
        {"service", "swap", SwapService},
        {"show", "devicetree", ShowDeviceTree},
        {"show", "diagnostics", ShowDiagnostics},
        {"test", "filesystem", TestFilesystem},
        {"test", "net", TestNet},
        {"test", "netservice", TestNetService},
        {"test", "wifi", TestWiFi},
        {"usb", "", Usb},
        {"wifi", "", WiFi},
    };
} // namespace

bool RunCommand(cli::CommandParser &parser, Session &session)
{
    const string_view verb(parser.CurrentToken());
    const char *token = nullptr;
    bool known = false;

    for (const Command &command : COMMANDS)
    {
        if (command.verb_ != verb)
        {
            continue;
        }

        if (command.noun_.empty())
        {
            command.run_(parser, session);
            return true;
        }

        if (!known)
        {
            known = true;
            token = parser.NextToken();
        }

        if (token == nullptr)
        {
            session << "Incomplete Command\n";
            return true;
        }

        if (command.noun_ == string_view(token))
        {
            command.run_(parser, session);
            return true;
        }
    }

    if (known && (verb == "test"))
    {
        return false;               //  the kernel may have it
    }

    if (known)
    {
        session << "Unrecognized token: " << string_view(token) << "\n";
    }

    return known;
}
