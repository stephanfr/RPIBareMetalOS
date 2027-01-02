// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  A driver that the kernel knows from its file only, and has nothing in it for.  It sends each request back.  Its records are
//      test_boot.record, which the kernel finds at its start, and test_late.record, which `test load` copies to the card's drivers.

#include "channels.h"
#include "program_swap.h"
#include "start_information.h"
#include "system_calls.h"

static int OpenChannel(uint32_t *channel, uint64_t *page)
{
    uint64_t data_size;

    //  The one that its record serves.

    if (sc_ChannelOpen(CHANNEL_NAME_TEST_LATE, channel, page, &data_size) == CHANNEL_SUCCESS)
    {
        return data_size == TEST_LATE_DATA_SIZE;
    }

    return sc_ChannelOpen(CHANNEL_NAME_TEST_BOOT, channel, page, &data_size) == CHANNEL_SUCCESS;
}

int main(const StartInformation *start)
{
    (void)start;

    uint32_t channel;
    uint64_t page;

    if ((sc_ProgramTakeOver() != PROGRAM_SUCCESS) || !OpenChannel(&channel, &page))
    {
        sc_Write("test-found driver: it could not open its channel\n");
        return 1;
    }

    const volatile uint8_t *request = (const volatile uint8_t *)(page + CHANNEL_REQUEST_OFFSET);
    volatile uint8_t *reply = (volatile uint8_t *)(page + CHANNEL_REPLY_OFFSET);

    for (;;)
    {
        const int length = sc_ChannelReceive(channel, CHANNEL_WAIT_FOREVER, 0);

        if (length == CHANNEL_QUIESCE)
        {
            sc_ProgramHandOver();
            continue;
        }

        if (length < 0)
        {
            return 1;
        }

        for (int i = 0; i < length; i++)
        {
            reply[i] = request[i];
        }

        sc_ChannelReply(channel, length, 0);
    }
}
