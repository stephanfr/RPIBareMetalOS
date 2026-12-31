// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <fixed_string>

#include "channels.h"
#include "commands.h"
#include "events.h"
#include "management.h"
#include "system_calls.h"

void RunKernelTest(cli::CommandParser &parser, Session &session)
{
    static_assert(MAX_CLI_COMMAND_LENGTH <= MANAGEMENT_COMMAND_MAX, "any line can be passed on");

    minstd::fixed_string<MANAGEMENT_COMMAND_MAX> line("test");

    for (const char *token = parser.CurrentToken(); token != nullptr; token = parser.NextToken())
    {
        line += " ";
        line += token;
    }

    if (sc_Manage(MANAGEMENT_START_COMMAND, line.data(), line.length()) != MANAGEMENT_SUCCESS)
    {
        session << "The kernel did not take the test\n";
        return;
    }

    AwaitKernelTest();
}

void AwaitKernelTest()
{
    while (sc_Manage(MANAGEMENT_COMMAND_RUNNING, nullptr, 0) > 0)
    {
        AwaitEvent(CHANNEL_WAIT_FOREVER);
    }
}
