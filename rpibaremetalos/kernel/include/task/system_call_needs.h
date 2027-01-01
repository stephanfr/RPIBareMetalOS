// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What an EL0 program must hold to make each system call, checked before the call's handler runs.  A handler still checks that
//      the device or channel it is asked for is one the program was given.

#include <stdint.h>

#include "task/grant_table.h"
#include "uapi/system_calls.h"

//  One or more of these: a program needs to hold only one of those a call names.

using ProgramHoldings = uint32_t;

constexpr ProgramHoldings HOLDS_NOTHING = 0;
constexpr ProgramHoldings HOLDS_PROCESS = 1 << 0;               //  every program: what it needs touches nothing outside it
constexpr ProgramHoldings HOLDS_DEVICE = 1 << 1;
constexpr ProgramHoldings HOLDS_CHANNEL_TO_SERVE = 1 << 2;
constexpr ProgramHoldings HOLDS_CHANNEL_TO_CALL = 1 << 3;
constexpr ProgramHoldings HOLDS_SIGNED_PROGRAM = 1 << 4;        //  the kernel checked its file's signature
constexpr ProgramHoldings HOLDS_CONSOLE_INPUT = 1 << 5;
constexpr ProgramHoldings HOLDS_MANAGEMENT = 1 << 6;             //  a group of sc_Manage()'s operations: Manage() checks which
constexpr ProgramHoldings HOLDS_INSPECTION = 1 << 7;

constexpr ProgramHoldings HoldingsOf(const GrantTable &grants, bool signed_program)
{
    const bool manages = !grants.System().ForEach([](SystemGroup group) { return !MANAGEMENT_GROUPS.Contains(group); });

    return HOLDS_PROCESS |
           (!grants.Devices().empty() ? HOLDS_DEVICE : HOLDS_NOTHING) |
           (!grants.Served().Empty() ? HOLDS_CHANNEL_TO_SERVE : HOLDS_NOTHING) |
           (!grants.Called().Empty() ? HOLDS_CHANNEL_TO_CALL : HOLDS_NOTHING) |
           (signed_program ? HOLDS_SIGNED_PROGRAM : HOLDS_NOTHING) |
           (grants.Allows(SystemGroup::CONSOLE_INPUT) ? HOLDS_CONSOLE_INPUT : HOLDS_NOTHING) |
           (manages ? HOLDS_MANAGEMENT : HOLDS_NOTHING) |
           (grants.Allows(SystemGroup::INSPECT) ? HOLDS_INSPECTION : HOLDS_NOTHING);
}

//  HOLDS_NOTHING for a call that no program may make, one that is missing here included.

constexpr ProgramHoldings NeededFor(uint64_t system_call)
{
    switch (system_call)
    {
    case SYS_WRITE_NUMBER:
    case SYS_MALLOC_NUMBER:
    case SYS_EXIT_NUMBER:
    case SYS_YIELD_NUMBER:
    case SYS_SLEEP_NUMBER:
    case SYS_FIND_STATISTIC_NUMBER:
    case SYS_READ_STATISTIC_NUMBER:
        return HOLDS_PROCESS;

    case SYS_DEVICE_OPEN_NUMBER:
    case SYS_DEVICE_TRANSFER_NUMBER:
    case SYS_INTERRUPT_WAIT_NUMBER:
    case SYS_INTERRUPT_ACK_NUMBER:
    case SYS_INTERRUPT_ROUTE_NUMBER:
        return HOLDS_DEVICE;

    case SYS_CHANNEL_OPEN_NUMBER:
    case SYS_CHANNEL_RECEIVE_NUMBER:
    case SYS_CHANNEL_RECEIVE_FROM_NUMBER:
    case SYS_CHANNEL_REPLY_NUMBER:
    case SYS_CHANNEL_POST_NUMBER:
        return HOLDS_CHANNEL_TO_SERVE;

    case SYS_CHANNEL_CONNECT_NUMBER:
    case SYS_CHANNEL_CALL_NUMBER:
    case SYS_CHANNEL_MAP_RINGS_NUMBER:
    case SYS_SERVER_RESTART_NUMBER:
        return HOLDS_CHANNEL_TO_CALL;

    case SYS_CHANNEL_NOTIFY_NUMBER:
        return HOLDS_CHANNEL_TO_SERVE | HOLDS_CHANNEL_TO_CALL;

    //  The kernel's own events, a swap among them, go to signed programs without a channel too.

    case SYS_EVENT_WAIT_NUMBER:
        return HOLDS_CHANNEL_TO_SERVE | HOLDS_CHANNEL_TO_CALL | HOLDS_SIGNED_PROGRAM;

    //  A test's server may run unsigned, and makes them as a driver does.

    case SYS_PROGRAM_TAKE_OVER_NUMBER:
    case SYS_PROGRAM_HAND_OVER_NUMBER:
    case SYS_PROGRAM_PASS_STATE_NUMBER:
    case SYS_PROGRAM_PASS_MORE_STATE_NUMBER:
    case SYS_PROGRAM_TAKE_STATE_NUMBER:
        return HOLDS_SIGNED_PROGRAM | HOLDS_CHANNEL_TO_SERVE;

    case SYS_CONSOLE_READ_NUMBER:
        return HOLDS_CONSOLE_INPUT;

    case SYS_MANAGE_NUMBER:
        return HOLDS_MANAGEMENT;

    case SYS_INSPECT_NUMBER:
    case SYS_FIND_PROCESS_NUMBER:
        return HOLDS_INSPECTION;

    default:
        return HOLDS_NOTHING;
    }
}

constexpr bool MayCall(ProgramHoldings held, uint64_t system_call)
{
    return (held & NeededFor(system_call)) != HOLDS_NOTHING;
}
