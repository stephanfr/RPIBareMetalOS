// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The command line.  It has the console's input, runs the commands it knows and passes the others to the kernel (management.h).

#include <stdint.h>

#include <array>
#include <fixed_string>
#include <string_view>

#include "cli/command_parser.h"
#include "line_editor.h"
#include "management.h"
#include "start_information.h"
#include "system_calls.h"

namespace
{
    using minstd::string_view;

    constexpr uint64_t INPUT_POLL_US = 10000;

    //  For the console to show what was written before a halt.

    constexpr uint64_t LAST_WORDS_US = 50000;

    static_assert(MAX_CLI_COMMAND_LENGTH <= MANAGEMENT_COMMAND_MAX, "any line can be passed on");

    [[noreturn]] void Fail(const char *what)
    {
        sc_Write("command line: ");
        sc_Write(what);
        sc_Write("\n");
        sc_Exit();

        for (;;)
        {
        }
    }

    class CommandLine
    {
    public:
        [[noreturn]] void Run()
        {
            //  One that the last command line started may be running still.

            AwaitKernelCommand();
            sc_Write("Command Line Interface\n");

            for (;;)
            {
                sc_Write("\n> ");
                ReadLine();
                Execute();
            }
        }

    private:
        minstd::array<char, CONSOLE_READ_MAX> input_;
        size_t next_ = 0;
        size_t end_ = 0;

        LineEditor<MAX_CLI_COMMAND_LENGTH> editor_;
        cli::CommandParser parser_;

        //  The program's only wait.  An event may be for something else than the caller waits for, so it looks again.

        void AwaitEvent(uint64_t timeout_us)
        {
            uint64_t events = 0;

            sc_EventWait(timeout_us, &events);

            //  Returns only if the swap was called off.

            if ((events & EVENT_HAND_OVER) != 0)
            {
                sc_DriverHandOver();
            }
        }

        void AwaitInput()
        {
            for (;;)
            {
                const int count = sc_ConsoleRead(input_.data(), input_.size());

                if (count > 0)
                {
                    next_ = 0;
                    end_ = static_cast<size_t>(count);
                    return;
                }

                if ((count != 0) && (count != CONSOLE_READ_AGAIN))
                {
                    Fail("it may not read the console");
                }

                AwaitEvent((count == 0) ? CHANNEL_WAIT_FOREVER : INPUT_POLL_US);
            }
        }

        //  What was typed past the line's end stays for the next.

        void ReadLine()
        {
            editor_.Clear();

            for (;;)
            {
                minstd::fixed_string<3 * CONSOLE_READ_MAX> echo;
                bool ended = false;

                while (!ended && (next_ < end_))
                {
                    const auto typed = editor_.Type(input_[next_++]);

                    echo.append(typed.echo_.data(), typed.echo_.length());
                    ended = typed.line_ended_;
                }

                if (!echo.empty())
                {
                    sc_Write(echo.c_str());
                }

                if (ended)
                {
                    return;
                }

                AwaitInput();
            }
        }

        void Execute()
        {
            const char *token = parser_.ParseLine(editor_.Line());

            if (token == nullptr)
            {
                return;
            }

            const string_view command(token);

            if (command == "halt")
            {
                Stop("\nHalting\n", MANAGEMENT_HALT);
            }
            else if (command == "reboot")
            {
                Stop("\nRebooting\n", MANAGEMENT_REBOOT);
            }
            else
            {
                PassOn();
            }
        }

        static void Stop(const char *message, uint32_t operation)
        {
            sc_Write(message);
            sc_Sleep(LAST_WORDS_US);
            sc_Manage(operation, nullptr, 0);
        }

        void PassOn()
        {
            const minstd::string &line = editor_.Line();

            if (sc_Manage(MANAGEMENT_START_COMMAND, line.data(), line.length()) != MANAGEMENT_SUCCESS)
            {
                sc_Write("The kernel did not take the command\n");
                return;
            }

            AwaitKernelCommand();
        }

        void AwaitKernelCommand()
        {
            for (;;)
            {
                const int running = sc_Manage(MANAGEMENT_COMMAND_RUNNING, nullptr, 0);

                if (running == 0)
                {
                    return;
                }

                if (running < 0)
                {
                    Fail("it may not manage the system");
                }

                AwaitEvent(CHANNEL_WAIT_FOREVER);
            }
        }
    };
} // namespace

extern "C" int main(const StartInformation *)
{
    if (sc_DriverTakeOver() != DRIVER_SUCCESS)
    {
        Fail("it could not take over");
    }

    static CommandLine command_line;

    command_line.Run();
}
