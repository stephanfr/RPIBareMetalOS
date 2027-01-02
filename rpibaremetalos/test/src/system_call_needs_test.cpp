// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "task/system_call_needs.h"

namespace
{
    constexpr uint64_t SAFE_CALLS[] = {SYS_WRITE_NUMBER, SYS_MALLOC_NUMBER, SYS_EXIT_NUMBER, SYS_YIELD_NUMBER,
                                       SYS_SLEEP_NUMBER, SYS_FIND_STATISTIC_NUMBER, SYS_READ_STATISTIC_NUMBER};

    bool IsSafe(uint64_t system_call)
    {
        for (uint64_t safe : SAFE_CALLS)
        {
            if (safe == system_call)
            {
                return true;
            }
        }

        return false;
    }

    //  The calls that 'grants' adds to the safe ones, one bit for each number.

    uint64_t CallsAdded(const GrantTable &grants, bool signed_program = false)
    {
        const ProgramHoldings held = HoldingsOf(grants, signed_program);
        uint64_t calls = 0;

        for (uint64_t number = 0; number < NUMBER_OF_SYSTEM_CALLS; number++)
        {
            calls |= (MayCall(held, number) && !IsSafe(number)) ? (1ull << number) : 0;
        }

        return calls;
    }

    template <typename... Numbers>
    constexpr uint64_t Calls(Numbers... numbers)
    {
        return ((1ull << numbers) | ...);
    }

    constexpr uint64_t SWAP_CALLS = Calls(SYS_PROGRAM_TAKE_OVER_NUMBER, SYS_PROGRAM_HAND_OVER_NUMBER, SYS_PROGRAM_PASS_STATE_NUMBER,
                                          SYS_PROGRAM_PASS_MORE_STATE_NUMBER, SYS_PROGRAM_TAKE_STATE_NUMBER);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(SystemCallNeedsTests)
    {};
#pragma GCC diagnostic pop

    TEST(SystemCallNeedsTests, UnsignedProgramWithoutGrantsMakesOnlyTheSafeCalls)
    {
        const ProgramHoldings held = HoldingsOf(GrantTable{}, false);

        for (uint64_t number = 0; number < NUMBER_OF_SYSTEM_CALLS; number++)
        {
            CHECK_EQUAL(IsSafe(number) ? number : ~number, MayCall(held, number) ? number : ~number);
        }
    }

    TEST(SystemCallNeedsTests, SignatureAddsOnlySwapsAndEvents)
    {
        CHECK_EQUAL(SWAP_CALLS | Calls(SYS_EVENT_WAIT_NUMBER), CallsAdded(GrantTable{}, true));
    }

    TEST(SystemCallNeedsTests, DeviceAddsOnlyDeviceCalls)
    {
        const GrantTable grants = GrantTable::Of(UserDeviceId::TEST_TIMER);

        CHECK_EQUAL(Calls(SYS_DEVICE_OPEN_NUMBER, SYS_DEVICE_TRANSFER_NUMBER, SYS_INTERRUPT_WAIT_NUMBER, SYS_INTERRUPT_ACK_NUMBER,
                          SYS_INTERRUPT_ROUTE_NUMBER),
                    CallsAdded(grants));
    }

    TEST(SystemCallNeedsTests, ChannelAddsOnlyTheCallsOfItsSide)
    {
        const GrantTable server = GrantTable::Of(ChannelGrant{.channel_ = ChannelId::TEST_ECHO, .serves_ = true});

        CHECK_EQUAL(Calls(SYS_CHANNEL_OPEN_NUMBER, SYS_CHANNEL_RECEIVE_NUMBER, SYS_CHANNEL_RECEIVE_FROM_NUMBER, SYS_CHANNEL_CLIENT_GRANT_NUMBER,
                          SYS_CHANNEL_REPLY_NUMBER, SYS_CHANNEL_POST_NUMBER, SYS_CHANNEL_NOTIFY_NUMBER, SYS_EVENT_WAIT_NUMBER),
                    CallsAdded(server));

        const GrantTable client = GrantTable::Of(ChannelGrant{.channel_ = ChannelId::WIFI, .serves_ = false});

        CHECK_EQUAL(Calls(SYS_CHANNEL_CONNECT_NUMBER, SYS_CHANNEL_CALL_NUMBER, SYS_CHANNEL_MAP_RINGS_NUMBER, SYS_SERVER_RESTART_NUMBER,
                          SYS_CHANNEL_NOTIFY_NUMBER, SYS_EVENT_WAIT_NUMBER),
                    CallsAdded(client));
    }

    TEST(SystemCallNeedsTests, EachRightToTheSystemAddsOnlyItsOwnCalls)
    {
        //  Every group a program may manage with, one at a time, and only sc_Manage().

        MANAGEMENT_GROUPS.ForEach([](SystemGroup group)
                                  {
                                      CHECK_EQUAL(Calls(SYS_MANAGE_NUMBER), CallsAdded(GrantTable::Of(group)));
                                      return true;
                                  });

        CHECK_EQUAL(Calls(SYS_CONSOLE_READ_NUMBER), CallsAdded(GrantTable::Of(SystemGroup::CONSOLE_INPUT)));
        CHECK_EQUAL(Calls(SYS_INSPECT_NUMBER, SYS_FIND_PROCESS_NUMBER), CallsAdded(GrantTable::Of(SystemGroup::INSPECT)));
    }

    TEST(SystemCallNeedsTests, CloneAndUnknownNumbersAreRefusedWhateverIsHeld)
    {
        constexpr ProgramHoldings EVERYTHING = ~HOLDS_NOTHING;

        CHECK_FALSE(MayCall(EVERYTHING, SYS_CLONE_NUMBER));
        CHECK_FALSE(MayCall(EVERYTHING, NUMBER_OF_SYSTEM_CALLS));
        CHECK_FALSE(MayCall(EVERYTHING, ~0ull));
    }

    TEST(SystemCallNeedsTests, EveryCallButCloneCanBeGranted)
    {
        for (uint64_t number = 0; number < NUMBER_OF_SYSTEM_CALLS; number++)
        {
            CHECK_EQUAL((number == SYS_CLONE_NUMBER) ? ~number : number, MayCall(~HOLDS_NOTHING, number) ? number : ~number);
        }
    }
}
