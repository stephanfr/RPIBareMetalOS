// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <format>

#include "commands.h"
#include "events.h"
#include "inspect.h"
#include "management.h"
#include "program_control.h"
#include "program_record.h"

namespace
{
    using cli::CommandParser;
    using minstd::string_view;

    constexpr uint64_t SWAP_POLL_US = 20000;
    constexpr uint64_t SWAP_LIMIT_US = 35000000;            //  longer than the kernel gives a swap

    struct Kind
    {
        uint32_t id_;
        string_view word_;
        string_view capitalized_;
    };

    constexpr Kind DRIVER = {.id_ = PROGRAM_KIND_DRIVER, .word_ = "driver", .capitalized_ = "Driver"};
    constexpr Kind SERVICE = {.id_ = PROGRAM_KIND_SERVICE, .word_ = "service", .capitalized_ = "Service"};

    void List(const Kind &kind, Session &session)
    {
        line_buffer line;

        session << minstd::format(line, "{:<16} State             Version  Process  Starts  Exits  Kills  Swaps  Rollbacks  Last restart delay (ms)\n", kind.capitalized_);

        const bool listed = InspectEach<ProgramInformation>(INSPECT_PROGRAMS, [&](const ProgramInformation &program)
        {
            if (program.kind_ != kind.id_)
            {
                return;
            }

            session << minstd::format(line, "{:<16} {:<17} {:>7}  {:>7}  {:>6}  {:>5}  {:>5}  {:>5}  {:>9}  {:>7}\n", TextOf(program.name_), TextOf(program.state_),
                                      program.version_, program.process_id_, program.starts_, program.exits_, program.kills_, program.swaps_,
                                      program.rollbacks_, program.last_restart_delay_ms_);
        });

        if (!listed)
        {
            session << minstd::format(line, "The kernel did not give the {}s' state\n", kind.word_);
        }
    }

    string_view WordOf(uint32_t type)
    {
        switch (type)
        {
        case PROGRAM_ENTRY_DEVICE:
            return "device";
        case PROGRAM_ENTRY_SERVE:
            return "serve";
        case PROGRAM_ENTRY_CHANNEL:
            return "channel";
        case PROGRAM_ENTRY_SYSTEM:
            return "system";
        case PROGRAM_ENTRY_RUN:
            return "run";
        default:
            return "?";
        }
    }

    void Load(const Kind &kind, CommandParser &parser, Session &session)
    {
        line_buffer line;

        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            session << minstd::format(line, "Usage: {} load NAME, for a {} whose file was copied to the card since the start\n", kind.word_, kind.word_);
            return;
        }

        const LoadAnswer answer = RequestLoad(string_view(name), kind.id_);

        switch (answer.result_)
        {
        case MANAGEMENT_SUCCESS:
            session << minstd::format(line, "{} '{}' loaded and started: see `list {}s`\n", kind.capitalized_, name, kind.word_);
            break;
        case MANAGEMENT_NO_DEVICE:
            session << minstd::format(line, "{} '{}' loaded, but this board has no device for it\n", kind.capitalized_, name);
            break;
        case MANAGEMENT_EXISTS:
            session << minstd::format(line, "There is a driver or service '{}' already: use `{} swap {}` for a new version\n", name, kind.word_, name);
            break;
        case MANAGEMENT_NOT_FOUND:
            session << minstd::format(line, "There is no file for a {} '{}' in /{}s\n", kind.word_, name, kind.word_);
            break;
        case MANAGEMENT_REFUSED:
            session << minstd::format(line, "{} '{}' refused: {}\n", kind.capitalized_, name, answer.reason_);
            break;
        default:
            session << minstd::format(line, "{} '{}' not loaded: the kernel's answer was {}\n", kind.capitalized_, name, answer.result_);
            break;
        }
    }

    //  A swap of this program ends it in one of the waits below.  Its successor prompts.

    void Swap(const Kind &kind, CommandParser &parser, Session &session)
    {
        line_buffer line;

        const char *name = parser.NextToken();
        const char *option = parser.NextToken();

        if ((name == nullptr) || ((option != nullptr) && (string_view(option) != "drop-state")))
        {
            session << minstd::format(line, "Usage: {} swap NAME [drop-state], where `list {}s` gives the names.  With drop-state its clients\n", kind.word_, kind.word_)
                    << "       lose what it keeps for them, such as connections and open files.\n";
            return;
        }

        const minstd::optional<ProgramInformation> before = InspectProgram(string_view(name));

        if (!before)
        {
            session << minstd::format(line, "There is no {} '{}': see `list {}s`\n", kind.word_, name, kind.word_);
            return;
        }

        if (before->kind_ != kind.id_)
        {
            const string_view other = (kind.id_ == SERVICE.id_) ? DRIVER.word_ : SERVICE.word_;

            session << minstd::format(line, "'{}' is a {}: use `{} swap {}`\n", name, other, other, name);
            return;
        }

        if (!RequestSwap(string_view(name), option != nullptr))
        {
            session << minstd::format(line, "{} '{}' is {}: only a running one can be swapped\n", kind.capitalized_, name, TextOf(before->state_));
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
            session << minstd::format(line, "{} '{}' swapped: version {} (process {}) gave way to version {} (process {})\n", kind.capitalized_, name, before->version_,
                                      before->process_id_, after->version_, after->process_id_);
        }
        else if (after && (after->failed_swaps_ != before->failed_swaps_))
        {
            session << minstd::format(line, "{} '{}' not swapped: {}\n", kind.capitalized_, name, TextOf(after->last_swap_failure_));
        }
        else
        {
            session << minstd::format(line, "{} '{}': the swap has not ended yet\n", kind.capitalized_, name);
        }
    }
} // namespace

void ListDrivers(CommandParser &, Session &session)
{
    List(DRIVER, session);
}

void ListServices(CommandParser &, Session &session)
{
    List(SERVICE, session);
}

//  Of one program or of all that run, as the lines of their records.

void ListGrants(CommandParser &parser, Session &session)
{
    line_buffer line;

    const char *name = parser.NextToken();
    bool found = false;

    const bool listed = InspectEach<GrantInformation>(INSPECT_GRANTS, [&](const GrantInformation &grant)
    {
        if ((name != nullptr) && (TextOf(grant.program_) != string_view(name)))
        {
            return;
        }

        found = true;

        if (grant.type_ == GRANT_INFORMATION_PROGRAM)
        {
            session << minstd::format(line, "{} (process {})\n", TextOf(grant.program_), grant.process_id_);

            if (grant.max_heap_ != 0)
            {
                session << minstd::format(line, "  memory   {} KB\n", grant.max_heap_ / 1024);
            }

            return;
        }

        session << minstd::format(line, "  {:<8} {}{}{}\n", WordOf(grant.type_), TextOf(grant.name_), TextOf(grant.attributes_).empty() ? "" : " ", TextOf(grant.attributes_));
    });

    if (!listed)
    {
        session << "The kernel did not give the programs' grants\n";
    }
    else if (!found)
    {
        session << minstd::format(line, "No driver or service '{}' is running\n", name);
    }
}

void LoadDriver(CommandParser &parser, Session &session)
{
    Load(DRIVER, parser, session);
}

void LoadService(CommandParser &parser, Session &session)
{
    Load(SERVICE, parser, session);
}

void SwapDriver(CommandParser &parser, Session &session)
{
    Swap(DRIVER, parser, session);
}

void SwapService(CommandParser &parser, Session &session)
{
    Swap(SERVICE, parser, session);
}
