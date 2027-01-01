// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  Who has a NIC's rings (userland/drivers/lib/ring_server.c, pure C compiled here as it is), on system calls that only
//      record what they were given.

#include <string.h>

#include "packet_ring.h"

//  Other tests define the system calls themselves.

#define sc_ChannelNotify RecordNotify

#include "../../userland/drivers/lib/ring_server.c"

#undef sc_ChannelNotify

namespace
{
    constexpr uint32_t CHANNEL = 5;
    constexpr uint32_t MTU = 1500;
    constexpr uint32_t CLIENT = 40;
    constexpr uint32_t ANOTHER_CLIENT = 41;
    constexpr uint32_t TOKEN = 0x1234;
    constexpr uint8_t MAC[PACKET_RING_MAC_LENGTH] = {2, 0, 0, 0, 0, 7};

    constexpr uint32_t INDICES[] = {PACKET_RING_TX_HEAD_OFFSET, PACKET_RING_TX_TAIL_OFFSET, PACKET_RING_RX_HEAD_OFFSET, PACKET_RING_RX_TAIL_OFFSET};

    alignas(64) uint8_t area[PACKET_RING_DATA_SIZE];

    struct Calls
    {
        uint32_t notifications_;
        uint32_t notified_;
    };

    Calls calls;

    uint32_t &Index(uint32_t offset)
    {
        return *reinterpret_cast<uint32_t *>(area + offset);
    }

    PacketRingStatus Status()
    {
        PacketRingStatus status;

        memcpy(&status, area + PACKET_RING_STATUS_OFFSET, sizeof(status));

        return status;
    }
} // namespace

extern "C"
{
    int RecordNotify(uint32_t channel, uint32_t client)
    {
        CHECK_EQUAL(CHANNEL, channel);
        calls.notifications_++;
        calls.notified_ = client;

        return CHANNEL_SUCCESS;
    }
}

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(RingServerTests)
    {
        RingServer server;

        void setup() override
        {
            memset(area, 0, sizeof(area));
            calls = {};
            Start();
        }

        //  As the next driver does.

        void Start()
        {
            RingServerOpen(&server, CHANNEL, area, MTU);
        }
    };
#pragma GCC diagnostic pop

    TEST(RingServerTests, ShowsAWholeStatus)
    {
        RingServerSetLink(&server, MAC, 1);
        RingServerSetLink(&server, MAC, 0);
        RingServerSetLink(&server, MAC, 1);

        const PacketRingStatus status = Status();

        CHECK_EQUAL(0U, status.sequence % 2);
        CHECK_EQUAL(0U, status.token);
        CHECK_EQUAL(1U, status.link_up);
        CHECK_EQUAL(2U, status.link_ups);
        CHECK_EQUAL(MTU, status.mtu);
        MEMCMP_EQUAL(MAC, status.mac, sizeof(MAC));
    }

    TEST(RingServerTests, TellsTheClientOfEachChangeAndOfFrames)
    {
        const uint8_t another_mac[PACKET_RING_MAC_LENGTH] = {2, 0, 0, 0, 0, 8};

        RingServerSetLink(&server, MAC, 1);
        CHECK_EQUAL(0, RingServerAttach(&server, CLIENT, TOKEN));
        CHECK_EQUAL(0U, calls.notifications_);

        RingServerSetLink(&server, MAC, 1);
        CHECK_EQUAL(0U, calls.notifications_);
        RingServerSetLink(&server, MAC, 0);
        CHECK_EQUAL(1U, calls.notifications_);
        RingServerSetLink(&server, another_mac, 0);
        CHECK_EQUAL(2U, calls.notifications_);
        MEMCMP_EQUAL(another_mac, Status().mac, sizeof(another_mac));

        RingServerNotify(&server);
        CHECK_EQUAL(3U, calls.notifications_);
        CHECK_EQUAL(CLIENT, calls.notified_);
    }

    TEST(RingServerTests, AttachingEmptiesTheRings)
    {
        RingServerSetLink(&server, MAC, 1);

        for (uint32_t index : INDICES)
        {
            Index(index) = 9;
        }

        CHECK_EQUAL(0, RingServerAttach(&server, CLIENT, TOKEN));
        CHECK_EQUAL(TOKEN, Status().token);
        CHECK_EQUAL(1U, Status().link_up);

        for (uint32_t index : INDICES)
        {
            CHECK_EQUAL(0U, Index(index));
        }
    }

    TEST(RingServerTests, RefusesTheKernelTokenZeroAndASecondClient)
    {
        CHECK_EQUAL(-1, RingServerAttach(&server, CHANNEL_KERNEL_CLIENT, TOKEN));
        CHECK_EQUAL(-1, RingServerAttach(&server, CLIENT, 0));

        CHECK_EQUAL(0, RingServerAttach(&server, CLIENT, TOKEN));
        Index(PACKET_RING_TX_HEAD_OFFSET) = 3;
        CHECK_EQUAL(-1, RingServerAttach(&server, ANOTHER_CLIENT, TOKEN + 1));
        CHECK_EQUAL(TOKEN, Status().token);
        CHECK_EQUAL(3U, Index(PACKET_RING_TX_HEAD_OFFSET));

        CHECK_EQUAL(0, RingServerAttach(&server, CLIENT, TOKEN + 2));
        CHECK_EQUAL(TOKEN + 2, Status().token);
    }

    TEST(RingServerTests, HasNoClientOnceItExits)
    {
        RingServerSetLink(&server, MAC, 1);
        (void)RingServerAttach(&server, CLIENT, TOKEN);
        RingServerClientExited(&server, ANOTHER_CLIENT);
        CHECK_EQUAL(CLIENT, server.client);

        RingServerClientExited(&server, CLIENT);
        CHECK_EQUAL(0U, server.client);
        CHECK_EQUAL(0U, Status().token);

        RingServerSetLink(&server, MAC, 0);
        RingServerSetLink(&server, MAC, 1);
        RingServerNotify(&server);
        CHECK_EQUAL(0U, calls.notifications_);

        CHECK_EQUAL(0, RingServerAttach(&server, ANOTHER_CLIENT, TOKEN));
        CHECK_EQUAL(1U, Status().link_up);
        CHECK_EQUAL(2U, Status().link_ups);
    }

    TEST(RingServerTests, TheNextDriverHasNoClientUntilOneAttaches)
    {
        (void)RingServerAttach(&server, CLIENT, TOKEN);

        Start();
        CHECK_EQUAL(0U, server.client);
        CHECK_EQUAL(TOKEN, Status().token);
        RingServerShow(&server);
        CHECK_EQUAL(0U, Status().token);

        CHECK_EQUAL(0, RingServerAttach(&server, CLIENT, TOKEN + 1));
    }

    TEST(RingServerTests, ASwapPassesTheClientOn)
    {
        RingServerSetLink(&server, MAC, 1);
        (void)RingServerAttach(&server, CLIENT, TOKEN);

        const RingServerState state = RingServerSave(&server);

        Start();
        CHECK_EQUAL(0, RingServerRestore(&server, &state));
        CHECK_EQUAL(TOKEN, Status().token);
        RingServerSetLink(&server, MAC, server.link_up);
        CHECK_EQUAL(TOKEN, Status().token);
        CHECK_EQUAL(1U, Status().link_ups);
        CHECK_EQUAL(CLIENT, calls.notified_);
    }

    TEST(RingServerTests, RefusesStateThatMakesNoSense)
    {
        const RingServerState bad_states[] = {
            {.client = CLIENT, .token = 0, .link_up = 1, .link_ups = 1},
            {.client = 0, .token = TOKEN, .link_up = 1, .link_ups = 1},
            {.client = 0, .token = 0, .link_up = 2, .link_ups = 1},
        };

        for (const RingServerState &state : bad_states)
        {
            CHECK_EQUAL(-1, RingServerRestore(&server, &state));
            CHECK_EQUAL(0U, server.client);
            CHECK_EQUAL(0U, server.link_ups);
        }
    }
}
