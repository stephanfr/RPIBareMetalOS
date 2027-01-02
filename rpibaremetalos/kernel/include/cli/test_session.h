// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the kernel's tests of programs share: a count of failed checks, and waiting for something to happen.

#include <stdint.h>

#include <chrono>
#include <format>
#include <string_view>

#include "cli/session_context.h"
#include "devices/physical_timer.h"
#include "services/program_manager.h"
#include "task/task_impl.h"
#include "task/tasks.h"

namespace cli::commands
{
    struct Session
    {
        CLISessionContext &context;
        uint32_t failures;

        bool Check(bool ok, minstd::string_view what)
        {
            if (!ok)
            {
                minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                context << minstd::format(buffer, "  FAIL: {}\n", what);
                failures++;
            }

            return ok;
        }
    };

    template <typename Done>
    bool Await(Done &&done, minstd::chrono::milliseconds limit = minstd::chrono::milliseconds(10000))
    {
        const auto deadline = PhysicalTimer::Now() + limit;

        while (PhysicalTimer::Now() < deadline)
        {
            if (done())
            {
                return true;
            }

            task::Task::GetTask().SleepFor(minstd::chrono::milliseconds(10));
        }

        return done();
    }

    //  Swaps a program, and waits for the end of it.  The program manager gives a new process 30 s to load.

    inline bool Swap(ProgramId id)
    {
        const ProgramStatus before = GetProgramStatus(id);
        const auto ended = [&]()
        {
            const ProgramStatus now = GetProgramStatus(id);

            return now.swaps + now.failed_swaps != before.swaps + before.failed_swaps;
        };

        return SwapProgram(id) && Await(ended, minstd::chrono::milliseconds(36000)) && (GetProgramStatus(id).swaps == before.swaps + 1);
    }
} // namespace cli::commands
