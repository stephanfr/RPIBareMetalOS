// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  A new version of the test-echo driver that takes over well, then exits: `test drivers` checks that the old one comes back.

#include "channels.h"
#include "program_swap.h"
#include "start_information.h"
#include "system_calls.h"

//  Long enough for the manager to see it serve: one that exits sooner has failed to take over, and is rolled back at once.

#define SERVES_FOR_US   500000

int main(const StartInformation *start)
{
    (void)start;

    uint32_t channel;
    uint64_t page;
    uint64_t data_size;

    if ((sc_ProgramTakeOver() == PROGRAM_SUCCESS) && (sc_ChannelOpen(CHANNEL_NAME_TEST_ECHO, &channel, &page, &data_size) == CHANNEL_SUCCESS))
    {
        sc_ChannelReceive(channel, SERVES_FOR_US, 0);
    }

    return 1;
}
