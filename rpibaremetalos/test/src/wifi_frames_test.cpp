// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The WiFi driver's side of the packet rings (userland/drivers/wifi/frames.c, pure C compiled here as it is) against the client's
//      side (packet_ring_client.h) over one data area.

#include "../../userland/drivers/wifi/frames.c"

#include "../../userland/services/network/packet_ring_client.h"

#include <string.h>

namespace
{
    using minstd::byte_view;
    using minimaltcpip::ethernet_frame;

    alignas(64) uint8_t area[PACKET_RING_DATA_SIZE];

    void Fill(uint8_t *frame, uint32_t length, uint32_t seed)
    {
        for (uint32_t i = 0; i < length; i++)
        {
            frame[i] = static_cast<uint8_t>(seed * 7 + i);
        }
    }

    ethernet_frame FrameOfLength(size_t length)
    {
        static const uint8_t zeros[ethernet_frame::CAPACITY] = {};

        return ethernet_frame(byte_view(zeros).first(length));
    }

    bool Matches(const uint8_t *frame, uint32_t length, uint32_t seed)
    {
        for (uint32_t i = 0; i < length; i++)
        {
            if (frame[i] != static_cast<uint8_t>(seed * 7 + i))
            {
                return false;
            }
        }

        return true;
    }

    void SetIndex(uint32_t offset, uint32_t value)
    {
        memcpy(area + offset, &value, sizeof(value));
    }

    uint32_t GetIndex(uint32_t offset)
    {
        uint32_t value;

        memcpy(&value, area + offset, sizeof(value));

        return value;
    }

    uint8_t *Slot(uint32_t ring_offset, uint32_t count)
    {
        return area + ring_offset + (count % PACKET_RING_SLOTS) * PACKET_RING_SLOT_SIZE;
    }

    struct Rings
    {
        PacketRing client;
        FrameRings driver;

        Rings()
        {
            memset(area, 0, sizeof(area));
            client.Attached(area);
            FramesAttach(&driver, area);
        }
    };

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(FrameRingReceiveTests)
    {};
#pragma GCC diagnostic pop

    TEST(FrameRingReceiveTests, FramesReachTheKernelInOrderAcrossManyLaps)
    {
        Rings rings;
        uint8_t frame[PACKET_RING_MAX_FRAME];
        ethernet_frame taken;
        uint32_t next = 0;

        for (uint32_t sent = 0; sent < 1000; sent++)
        {
            const uint32_t length = PACKET_RING_MIN_FRAME + (sent * 37) % (PACKET_RING_MAX_FRAME - PACKET_RING_MIN_FRAME + 1);

            Fill(frame, length, sent);
            CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, length));

            if ((sent % 7) == 6)
            {
                while (rings.client.Receive(taken) == PacketRing::Result::SUCCESS)
                {
                    const uint32_t expected = PACKET_RING_MIN_FRAME + (next * 37) % (PACKET_RING_MAX_FRAME - PACKET_RING_MIN_FRAME + 1);

                    CHECK_EQUAL(expected, taken.length());
                    CHECK_TRUE(Matches(taken.bytes().data(), static_cast<uint32_t>(taken.length()), next));
                    next++;
                }
            }
        }

        CHECK_EQUAL(1000, rings.driver.statistics.received);
        CHECK_EQUAL(1000, rings.driver.received);
        CHECK_EQUAL(0, rings.driver.statistics.receive_drops);
    }

    TEST(FrameRingReceiveTests, AFullRingDropsUntilTheKernelTakesAFrame)
    {
        Rings rings;
        uint8_t frame[64];
        ethernet_frame taken;

        Fill(frame, sizeof(frame), 1);

        for (uint32_t i = 0; i < PACKET_RING_SLOTS; i++)
        {
            CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, sizeof(frame)));
        }

        CHECK_EQUAL(FRAMES_FULL, FramesPut(&rings.driver, frame, sizeof(frame)));
        CHECK_EQUAL(1, rings.driver.statistics.receive_drops);

        CHECK_EQUAL(static_cast<int>(PacketRing::Result::SUCCESS), static_cast<int>(rings.client.Receive(taken)));
        CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, sizeof(frame)));
        CHECK_EQUAL(FRAMES_FULL, FramesPut(&rings.driver, frame, sizeof(frame)));
    }

    TEST(FrameRingReceiveTests, LengthsOutsideAnEthernetFrameAreDropped)
    {
        Rings rings;
        uint8_t frame[PACKET_RING_MAX_FRAME + 1] = {};

        CHECK_EQUAL(FRAMES_BAD_LENGTH, FramesPut(&rings.driver, frame, PACKET_RING_MIN_FRAME - 1));
        CHECK_EQUAL(FRAMES_BAD_LENGTH, FramesPut(&rings.driver, frame, PACKET_RING_MAX_FRAME + 1));
        CHECK_EQUAL(FRAMES_BAD_LENGTH, FramesPut(&rings.driver, frame, 0));
        CHECK_EQUAL(3, rings.driver.statistics.receive_drops);
        CHECK_EQUAL(0, GetIndex(PACKET_RING_RX_HEAD_OFFSET));

        CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, PACKET_RING_MIN_FRAME));
        CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, PACKET_RING_MAX_FRAME));
    }

    TEST(FrameRingReceiveTests, AttachPicksUpTheIndicesAndCountsWrapPastTwoToThe32)
    {
        Rings rings;
        uint8_t frame[100];
        const uint32_t start = 0xFFFFFFF0u;

        SetIndex(PACKET_RING_RX_HEAD_OFFSET, start);
        SetIndex(PACKET_RING_RX_TAIL_OFFSET, start);
        SetIndex(PACKET_RING_TX_TAIL_OFFSET, start);
        SetIndex(PACKET_RING_TX_HEAD_OFFSET, start);
        FramesAttach(&rings.driver, area);

        for (uint32_t i = 0; i < 2 * PACKET_RING_SLOTS; i++)
        {
            const uint32_t count = start + i;

            Fill(frame, sizeof(frame), i);
            CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, sizeof(frame)));

            const uint8_t *slot = Slot(PACKET_RING_RX_OFFSET, count);
            uint16_t length;

            memcpy(&length, slot, sizeof(length));
            CHECK_EQUAL(sizeof(frame), length);
            CHECK_TRUE(Matches(slot + PACKET_RING_FRAME_OFFSET, sizeof(frame), i));
            SetIndex(PACKET_RING_RX_TAIL_OFFSET, count + 1);
        }

        CHECK_EQUAL(start + 2 * PACKET_RING_SLOTS, GetIndex(PACKET_RING_RX_HEAD_OFFSET));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(FrameRingTransmitTests)
    {};
#pragma GCC diagnostic pop

    TEST(FrameRingTransmitTests, TheKernelsFramesArePeekedInOrderUntilConsumed)
    {
        Rings rings;
        ethernet_frame frame;
        const uint8_t *peeked = nullptr;
        uint32_t length = 0;

        CHECK_FALSE(FramesPeek(&rings.driver, &peeked, &length));

        for (uint32_t i = 0; i < 3; i++)
        {
            uint8_t bytes[ethernet_frame::CAPACITY];

            Fill(bytes, 60 + i, i);
            frame = ethernet_frame(byte_view(bytes).first(60 + i));
            CHECK_EQUAL(static_cast<int>(PacketRing::Result::SUCCESS), static_cast<int>(rings.client.Transmit(frame)));
        }

        for (uint32_t i = 0; i < 3; i++)
        {
            CHECK_TRUE(FramesPeek(&rings.driver, &peeked, &length));
            CHECK_TRUE(FramesPeek(&rings.driver, &peeked, &length));
            CHECK_EQUAL(60 + i, length);
            CHECK_TRUE(Matches(peeked, length, i));
            FramesConsume(&rings.driver);
        }

        CHECK_FALSE(FramesPeek(&rings.driver, &peeked, &length));
        CHECK_EQUAL(3, GetIndex(PACKET_RING_TX_TAIL_OFFSET));
    }

    TEST(FrameRingTransmitTests, ConsumingMakesRoomForTheKernelAgain)
    {
        Rings rings;
        const ethernet_frame frame = FrameOfLength(64);
        const uint8_t *peeked = nullptr;
        uint32_t length = 0;

        for (uint32_t i = 0; i < PACKET_RING_SLOTS; i++)
        {
            CHECK_EQUAL(static_cast<int>(PacketRing::Result::SUCCESS), static_cast<int>(rings.client.Transmit(frame)));
        }

        CHECK_EQUAL(static_cast<int>(PacketRing::Result::FULL), static_cast<int>(rings.client.Transmit(frame)));

        for (uint32_t lap = 0; lap < 5 * PACKET_RING_SLOTS; lap++)
        {
            CHECK_TRUE(FramesPeek(&rings.driver, &peeked, &length));
            FramesConsume(&rings.driver);
            CHECK_EQUAL(static_cast<int>(PacketRing::Result::SUCCESS), static_cast<int>(rings.client.Transmit(frame)));
        }
    }

    TEST(FrameRingTransmitTests, ImpossibleSlotsAndHeadsAreSkipped)
    {
        Rings rings;
        const uint8_t *peeked = nullptr;
        uint32_t length = 0;
        const uint16_t lengths[] = {PACKET_RING_MIN_FRAME - 1, PACKET_RING_MAX_FRAME + 1, 0xFFFF, 60};

        for (uint32_t i = 0; i < 4; i++)
        {
            memcpy(Slot(PACKET_RING_TX_OFFSET, i), &lengths[i], sizeof(lengths[i]));
        }

        SetIndex(PACKET_RING_TX_HEAD_OFFSET, 4);

        CHECK_TRUE(FramesPeek(&rings.driver, &peeked, &length));
        CHECK_EQUAL(60, length);
        CHECK_EQUAL(3, rings.driver.statistics.bad_slots);
        CHECK_EQUAL(3, GetIndex(PACKET_RING_TX_TAIL_OFFSET));
        FramesConsume(&rings.driver);

        //  A head more than a ring ahead: everything up to it is given up.

        SetIndex(PACKET_RING_TX_HEAD_OFFSET, 4 + PACKET_RING_SLOTS + 1);
        CHECK_FALSE(FramesPeek(&rings.driver, &peeked, &length));
        CHECK_EQUAL(1, rings.driver.statistics.bad_heads);
        CHECK_EQUAL(4 + PACKET_RING_SLOTS + 1, GetIndex(PACKET_RING_TX_TAIL_OFFSET));

        //  And one behind the tail is as far ahead as it can be.

        SetIndex(PACKET_RING_TX_HEAD_OFFSET, 4 + PACKET_RING_SLOTS);
        CHECK_FALSE(FramesPeek(&rings.driver, &peeked, &length));
        CHECK_EQUAL(2, rings.driver.statistics.bad_heads);
    }

    TEST(FrameRingTransmitTests, ASuccessorStartsFromTheIndicesItFinds)
    {
        Rings rings;
        const ethernet_frame frame = FrameOfLength(64);
        const uint8_t *peeked = nullptr;
        uint32_t length = 0;

        for (uint32_t i = 0; i < 10; i++)
        {
            rings.client.Transmit(frame);
            FramesPeek(&rings.driver, &peeked, &length);
            FramesConsume(&rings.driver);
            FramesPut(&rings.driver, frame.bytes().data(), static_cast<uint32_t>(frame.length()));
        }

        for (const uint32_t index : {PACKET_RING_TX_HEAD_OFFSET, PACKET_RING_TX_TAIL_OFFSET, PACKET_RING_RX_HEAD_OFFSET, PACKET_RING_RX_TAIL_OFFSET})
        {
            SetIndex(index, 0);
        }

        rings.client.Attached(area);
        FramesAttach(&rings.driver, area);

        CHECK_EQUAL(0, rings.driver.tx_tail);
        CHECK_EQUAL(0, rings.driver.rx_head);
        CHECK_EQUAL(0, rings.driver.statistics.received);
        CHECK_EQUAL(static_cast<int>(PacketRing::Result::SUCCESS), static_cast<int>(rings.client.Transmit(frame)));
        CHECK_TRUE(FramesPeek(&rings.driver, &peeked, &length));
    }

    TEST(FrameRingReceiveTests, StartsAgainFromEmptyRings)
    {
        Rings rings;
        const uint8_t frame[60] = {};

        CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, sizeof(frame)));
        memset(area, 0, PACKET_RING_STATUS_OFFSET);
        FramesRestart(&rings.driver);
        CHECK_EQUAL(0U, rings.driver.received);

        CHECK_EQUAL(FRAMES_OK, FramesPut(&rings.driver, frame, sizeof(frame)));
        CHECK_EQUAL(1U, GetIndex(PACKET_RING_RX_HEAD_OFFSET));
    }
} // namespace
