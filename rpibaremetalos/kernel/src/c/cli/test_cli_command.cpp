// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  test cli: the command line, a program at EL0, is killed and swapped while it waits for this command, which runs on.  The new
//      one prompts only once the command has ended.

#include "cli/test_command.h"

#include <chrono>
#include <format>

#include "devices/physical_timer.h"
#include "services/program_manager.h"
#include "task/tasks.h"

namespace cli::commands
{
    namespace cli_test
    {
        using minstd::chrono::duration_cast;
        using minstd::chrono::milliseconds;

        constexpr milliseconds POLL(10);

        //  Longer than the program manager gives a swap, 30 s of it to load the file.

        constexpr milliseconds LIMIT(36000);

        //  The time it took, or a negative one if it didn't happen.

        template <typename Condition>
        milliseconds Await(Condition condition)
        {
            const auto start = PhysicalTimer::Now();

            for (;;)
            {
                const milliseconds waited = duration_cast<milliseconds>(PhysicalTimer::Now() - start);

                if (condition(GetProgramStatus(ProgramId::CLI)))
                {
                    return waited;
                }

                if (waited >= LIMIT)
                {
                    return milliseconds(-1);
                }

                task::Task::GetTask().SleepFor(POLL);
            }
        }

        uint32_t CheckKill(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const ProgramStatus before = GetProgramStatus(ProgramId::CLI);

            RestartProgram(ProgramId::CLI);

            const milliseconds took = Await([&](const ProgramStatus &now)
                                            { return (now.state == ProgramState::RUNNING) && (now.process_id != 0) && (now.process_id != before.process_id); });

            if (took.count() < 0)
            {
                context << "  FAIL: no new command line after a kill\n";
                return 1;
            }

            context << minstd::format(buffer, "  killed: process {} gave way to {}\n", before.process_id, GetProgramStatus(ProgramId::CLI).process_id);
            return 0;
        }

        uint32_t CheckSwap(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            ProgramStatus before = GetProgramStatus(ProgramId::CLI);

            if (!SwapProgram(ProgramId::CLI))
            {
                context << "  FAIL: the swap was refused\n";
                return 1;
            }

            const auto ended = [&](const ProgramStatus &now)
            { return (now.swaps != before.swaps) || (now.failed_swaps != before.failed_swaps); };

            milliseconds took = Await(ended);
            ProgramStatus after = GetProgramStatus(ProgramId::CLI);

            //  The command line that runs this may have taken over so recently that its own swap was counted only now.

            if ((after.swaps != before.swaps) && (after.process_id == before.process_id))
            {
                before = after;
                took = Await(ended);
                after = GetProgramStatus(ProgramId::CLI);
            }

            if ((took.count() < 0) || (after.swaps != before.swaps + 1) || (after.process_id == before.process_id) || (after.exits != before.exits))
            {
                context << minstd::format(buffer, "  FAIL: not swapped: {}\n", after.last_swap_failure);
                return 1;
            }

            context << minstd::format(buffer, "  swapped: process {} handed over to {}\n", before.process_id, after.process_id);
            return 0;
        }
    } // namespace cli_test

    const CLITestCLICommand CLITestCLICommand::instance;

    void CLITestCLICommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        context << "\ntest cli: the command line is killed and swapped while this command runs\n";

        //  Swapped both before and after a kill: a process that took over has to hand over too.

        const uint32_t failures = cli_test::CheckSwap(context) + cli_test::CheckSwap(context) + cli_test::CheckKill(context) + cli_test::CheckSwap(context);

        context << ((failures == 0) ? "PASS: command line test\n" : "FAIL: command line test\n");
    }
} // namespace cli::commands
