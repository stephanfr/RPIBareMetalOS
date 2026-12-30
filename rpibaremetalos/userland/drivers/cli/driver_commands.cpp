// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <format>

#include "commands.h"
#include "events.h"
#include "inspect.h"
#include "program_control.h"

namespace
{
    using cli::CommandParser;
    using minstd::string_view;

    constexpr uint64_t SWAP_POLL_US = 20000;
    constexpr uint64_t SWAP_LIMIT_US = 35000000;            //  longer than the kernel gives a swap
} // namespace

void ListDrivers(CommandParser &, Session &session)
{
    line_buffer line;

    session << "Driver           State             Version  Process  Starts  Exits  Kills  Swaps  Rollbacks  Last restart delay (ms)\n";

    const bool listed = InspectEach<ProgramInformation>(INSPECT_PROGRAMS, [&](const ProgramInformation &driver)
    {
        session << minstd::format(line, "{:<16} {:<17} {:>7}  {:>7}  {:>6}  {:>5}  {:>5}  {:>5}  {:>9}  {:>7}\n", TextOf(driver.name_), TextOf(driver.state_),
                                  driver.version_, driver.process_id_, driver.starts_, driver.exits_, driver.kills_, driver.swaps_,
                                  driver.rollbacks_, driver.last_restart_delay_ms_);
    });

    if (!listed)
    {
        session << "The kernel did not give the drivers' state\n";
    }
}

//  A swap of this program ends it in one of the waits below.  Its successor prompts.

void SwapProgram(CommandParser &parser, Session &session)
{
    line_buffer line;

    const char *name = parser.NextToken();
    const char *option = parser.NextToken();

    if ((name == nullptr) || ((option != nullptr) && (string_view(option) != "drop-state")))
    {
        session << "Usage: driver swap NAME [drop-state], where `list drivers` gives the names.  With drop-state its clients\n"
                   "       lose what it keeps for them, such as connections and open files.\n";
        return;
    }

    const minstd::optional<ProgramInformation> before = InspectProgram(string_view(name));

    if (!before)
    {
        session << minstd::format(line, "There is no driver '{}': see `list drivers`\n", name);
        return;
    }

    if (!RequestSwap(string_view(name), option != nullptr))
    {
        session << minstd::format(line, "Driver '{}' is {}: only a running one can be swapped\n", name, TextOf(before->state_));
        return;
    }

    if (string_view(name) == "cli")
    {
        session << "A new command line takes over\n";
    }

    minstd::optional<ProgramInformation> after = before;

    for (uint64_t waited = 0; (waited < SWAP_LIMIT_US) && after && (after->swaps_ == before->swaps_) && (after->failed_swaps_ == before->failed_swaps_); waited += SWAP_POLL_US)
    {
        AwaitEvent(SWAP_POLL_US);
        after = InspectProgram(string_view(name));
    }

    if (after && (after->swaps_ != before->swaps_))
    {
        session << minstd::format(line, "Driver '{}' swapped: version {} (process {}) gave way to version {} (process {})\n", name, before->version_,
                                  before->process_id_, after->version_, after->process_id_);
    }
    else if (after && (after->failed_swaps_ != before->failed_swaps_))
    {
        session << minstd::format(line, "Driver '{}' not swapped: {}\n", name, TextOf(after->last_swap_failure_));
    }
    else
    {
        session << minstd::format(line, "Driver '{}': the swap has not ended yet\n", name);
    }
}
