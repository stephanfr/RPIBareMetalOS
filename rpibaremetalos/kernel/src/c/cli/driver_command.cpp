// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/driver_command.h"

#include <format>

#include "services/driver_manager.h"
#include "task/tasks.h"

namespace cli::commands
{
    const CLIDriverSwapCommand CLIDriverSwapCommand::instance;
    const CLIDriverCommand CLIDriverCommand::instance;

    void CLIDriverSwapCommand::ProcessToken(CommandParser &parser,
                                            CLISessionContext &context) const
    {
        using minstd::chrono::milliseconds;

        constexpr milliseconds POLL(20);
        constexpr milliseconds LIMIT(35000);                //  longer than the driver manager gives a swap

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        const char *name = parser.NextToken();

        const char *option = parser.NextToken();

        if ((name == nullptr) || ((option != nullptr) && (minstd::string_view(option) != "drop-state")))
        {
            context << "Usage: driver swap NAME [drop-state], where `list drivers` gives the names.  With drop-state its clients\n"
                       "       lose what it keeps for them, such as connections and open files.\n";
            return;
        }

        const minstd::optional<DriverId> id = FindDriver(minstd::string_view(name));

        if (!id)
        {
            context << minstd::format(buffer, "There is no driver '{}': see `list drivers`\n", name);
            return;
        }

        const DriverStatus before = GetDriverStatus(*id);

        if (!SwapDriver(*id, (option != nullptr) ? SwapState::DROP : SwapState::PASS_ON))
        {
            context << minstd::format(buffer, "Driver '{}' is {}: only a running one can be swapped\n", name, ToString(before.state));
            return;
        }

        DriverStatus after = before;

        for (milliseconds waited(0); (waited < LIMIT) && (after.swaps == before.swaps) && (after.failed_swaps == before.failed_swaps); waited += POLL)
        {
            task::Task::GetTask().SleepFor(POLL);
            after = GetDriverStatus(*id);
        }

        if (after.swaps != before.swaps)
        {
            context << minstd::format(buffer, "Driver '{}' swapped: version {} (process {}) gave way to version {} (process {})\n", name, before.version,
                                      before.process_id, after.version, after.process_id);
        }
        else if (after.failed_swaps != before.failed_swaps)
        {
            context << minstd::format(buffer, "Driver '{}' not swapped: {}\n", name, after.last_swap_failure);
        }
        else
        {
            context << minstd::format(buffer, "Driver '{}': the swap has not ended yet\n", name);
        }
    }
} // namespace cli::commands
