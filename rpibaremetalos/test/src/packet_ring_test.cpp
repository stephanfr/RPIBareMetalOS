// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "net/packet_ring.h"

#include <string.h>

namespace
{
    //  The channel's data area, and the driver's side of the rings, as a NIC driver would keep it.

    class FakeDriver
    {
    public:
        static uint8_t area[PACKET_RING_DATA_SIZE];

        FakeDriver()
        {
            memset(area, 0xA5, sizeof(area));
        }

        uint32_t &Index(uint32_t offset)
        {
            return *reinterpret_cast<uint32_t *>(area + offset);
        }

        uint8_t *Slot(uint32_t ring_offset, uint32_t count)
        {
            return area + ring_offset + (count % PACKET_RING_SLOTS) * PACKET_RING_SLOT_SIZE;
        }

        uint16_t SlotLength(uint32_t ring_offset, uint32_t count)
        {
            uint16_t length;
            memcpy(&length, Slot(ring_offset, count), sizeof(length));
            return length;
        }

        //  Takes the next transmitted frame; its length, or 0 if there is none.

        size_t TakeTransmitted(uint8_t *frame)
        {
            if (tx_tail == Index(PACKET_RING_TX_HEAD_OFFSET))
            {
                return 0;
            }

            const uint16_t length = SlotLength(PACKET_RING_TX_OFFSET, tx_tail);

            memcpy(frame, Slot(PACKET_RING_TX_OFFSET, tx_tail) + PACKET_RING_FRAME_OFFSET, length);
            Index(PACKET_RING_TX_TAIL_OFFSET) = ++tx_tail;

            return length;
        }

        //  False when the receive ring is full.

        bool Deliver(const uint8_t *frame, uint16_t length)
        {
            if (rx_head - Index(PACKET_RING_RX_TAIL_OFFSET) >= PACKET_RING_SLOTS)
            {
                return false;
            }

            uint8_t *slot = Slot(PACKET_RING_RX_OFFSET, rx_head);

            memcpy(slot, &length, sizeof(length));
            memcpy(slot + PACKET_RING_FRAME_OFFSET, frame, length);
            Index(PACKET_RING_RX_HEAD_OFFSET) = ++rx_head;

            return true;
        }

        uint32_t tx_tail = 0;
        uint32_t rx_head = 0;
    };

    uint8_t FakeDriver::area[PACKET_RING_DATA_SIZE];

    void FillFrame(uint8_t *frame, size_t length, uint32_t seed)
    {
        for (size_t i = 0; i < length; i++)
        {
            frame[i] = static_cast<uint8_t>(seed * 31 + i);
        }
    }

    int Result(PacketRing::Result result)
    {
        return static_cast<int>(result);
    }

    const int SUCCESS = Result(PacketRing::Result::SUCCESS);
    const int EMPTY = Result(PacketRing::Result::EMPTY);
    const int FULL = Result(PacketRing::Result::FULL);
    const int BAD_LENGTH = Result(PacketRing::Result::BAD_LENGTH);
    const int PROTOCOL_ERROR = Result(PacketRing::Result::PROTOCOL_ERROR);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(PacketRingLayoutTests)
    {};
#pragma GCC diagnostic pop

    TEST(PacketRingLayoutTests, RegionsFollowEachOtherWithoutOverlap)
    {
        CHECK_TRUE(PACKET_RING_INDICES_OFFSET >= PACKET_RING_CALL_AREA_SIZE);
        CHECK_TRUE(PACKET_RING_RX_TAIL_OFFSET + sizeof(uint32_t) <= PACKET_RING_TX_OFFSET);
        CHECK_EQUAL(PACKET_RING_TX_OFFSET + PACKET_RING_SLOTS * PACKET_RING_SLOT_SIZE, PACKET_RING_RX_OFFSET);
        CHECK_EQUAL(0, PACKET_RING_DATA_SIZE % 4096);
        CHECK_TRUE(PACKET_RING_DATA_SIZE + CHANNEL_CONTROL_SIZE <= 0x40000);
        CHECK_EQUAL(0, (PACKET_RING_FRAME_OFFSET + 14) % 4);
    }

    TEST(PacketRingLayoutTests, EachIndexHasItsOwnCacheLine)
    {
        const uint32_t offsets[] = {PACKET_RING_TX_HEAD_OFFSET, PACKET_RING_TX_TAIL_OFFSET, PACKET_RING_RX_HEAD_OFFSET,
                                    PACKET_RING_RX_TAIL_OFFSET};

        for (uint32_t i = 0; i < 4; i++)
        {
            CHECK_EQUAL(0, offsets[i] % 64);

            for (uint32_t j = i + 1; j < 4; j++)
            {
                CHECK_TRUE(offsets[i] / 64 != offsets[j] / 64);
            }
        }
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(PacketRingTransmitTests)
    {};
#pragma GCC diagnostic pop

    TEST(PacketRingTransmitTests, SetMemoryZeroesEveryIndex)
    {
        FakeDriver driver;
        PacketRing ring;

        ring.SetMemory(FakeDriver::area);

        CHECK_EQUAL(0, driver.Index(PACKET_RING_TX_HEAD_OFFSET));
        CHECK_EQUAL(0, driver.Index(PACKET_RING_TX_TAIL_OFFSET));
        CHECK_EQUAL(0, driver.Index(PACKET_RING_RX_HEAD_OFFSET));
        CHECK_EQUAL(0, driver.Index(PACKET_RING_RX_TAIL_OFFSET));
        CHECK_EQUAL(0, ring.TransmitPending());
    }

    TEST(PacketRingTransmitTests, FramesReachTheDriverInOrderWithTheirLengths)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[PACKET_RING_MAX_FRAME];
        uint8_t taken[PACKET_RING_MAX_FRAME];
        uint8_t expected[PACKET_RING_MAX_FRAME];

        ring.SetMemory(FakeDriver::area);

        for (uint32_t i = 0; i < 5; i++)
        {
            FillFrame(frame, 60 + i, i);
            CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, 60 + i)));
        }

        CHECK_EQUAL(5, driver.Index(PACKET_RING_TX_HEAD_OFFSET));
        CHECK_EQUAL(5, ring.TransmitPending());

        for (uint32_t i = 0; i < 5; i++)
        {
            FillFrame(expected, 60 + i, i);
            CHECK_EQUAL(60 + i, driver.TakeTransmitted(taken));
            MEMCMP_EQUAL(expected, taken, 60 + i);
        }

        CHECK_EQUAL(0, driver.TakeTransmitted(taken));
        CHECK_EQUAL(0, ring.TransmitPending());
    }

    TEST(PacketRingTransmitTests, AFullRingRefusesUntilTheDriverTakesAFrame)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[64] = {};
        uint8_t taken[PACKET_RING_MAX_FRAME];

        ring.SetMemory(FakeDriver::area);

        for (uint32_t i = 0; i < PACKET_RING_SLOTS; i++)
        {
            CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, sizeof(frame))));
        }

        CHECK_EQUAL(FULL, Result(ring.Transmit(frame, sizeof(frame))));
        CHECK_EQUAL(PACKET_RING_SLOTS, ring.TransmitPending());

        CHECK_EQUAL(64, driver.TakeTransmitted(taken));
        CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, sizeof(frame))));
        CHECK_EQUAL(FULL, Result(ring.Transmit(frame, sizeof(frame))));
    }

    TEST(PacketRingTransmitTests, FramesOutsideTheEthernetSizesAreRefused)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[PACKET_RING_MAX_FRAME + 1] = {};

        ring.SetMemory(FakeDriver::area);

        CHECK_EQUAL(BAD_LENGTH, Result(ring.Transmit(frame, PACKET_RING_MIN_FRAME - 1)));
        CHECK_EQUAL(BAD_LENGTH, Result(ring.Transmit(frame, PACKET_RING_MAX_FRAME + 1)));
        CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, PACKET_RING_MIN_FRAME)));
        CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, PACKET_RING_MAX_FRAME)));
        CHECK_EQUAL(2, ring.TransmitPending());
    }

    TEST(PacketRingTransmitTests, ADriverTailOutsideTheRingIsAProtocolError)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[64] = {};

        ring.SetMemory(FakeDriver::area);
        CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, sizeof(frame))));

        driver.Index(PACKET_RING_TX_TAIL_OFFSET) = 2; //  past the head
        CHECK_EQUAL(PROTOCOL_ERROR, Result(ring.Transmit(frame, sizeof(frame))));
        CHECK_EQUAL(PACKET_RING_SLOTS + 1, ring.TransmitPending());

        driver.Index(PACKET_RING_TX_TAIL_OFFSET) = 0x80000000;
        CHECK_EQUAL(PROTOCOL_ERROR, Result(ring.Transmit(frame, sizeof(frame))));

        driver.Index(PACKET_RING_TX_TAIL_OFFSET) = 1; //  sane again
        CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, sizeof(frame))));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(PacketRingReceiveTests)
    {};
#pragma GCC diagnostic pop

    TEST(PacketRingReceiveTests, AnEmptyRingHasNothing)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[PACKET_RING_MAX_FRAME];
        size_t length = 99;

        ring.SetMemory(FakeDriver::area);

        CHECK_EQUAL(EMPTY, Result(ring.Receive(frame, sizeof(frame), length)));
        CHECK_EQUAL(99, length);
    }

    TEST(PacketRingReceiveTests, FramesComeOutInOrderAndFreeTheirSlots)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[PACKET_RING_MAX_FRAME];
        uint8_t expected[PACKET_RING_MAX_FRAME];
        size_t length = 0;

        ring.SetMemory(FakeDriver::area);

        for (uint32_t i = 0; i < PACKET_RING_SLOTS; i++)
        {
            FillFrame(frame, 100 + i, i);
            CHECK_TRUE(driver.Deliver(frame, static_cast<uint16_t>(100 + i)));
        }

        CHECK_FALSE(driver.Deliver(frame, 100));

        for (uint32_t i = 0; i < PACKET_RING_SLOTS; i++)
        {
            FillFrame(expected, 100 + i, i);
            CHECK_EQUAL(SUCCESS, Result(ring.Receive(frame, sizeof(frame), length)));
            CHECK_EQUAL(100 + i, length);
            MEMCMP_EQUAL(expected, frame, length);
            CHECK_EQUAL(i + 1, driver.Index(PACKET_RING_RX_TAIL_OFFSET));
        }

        CHECK_EQUAL(EMPTY, Result(ring.Receive(frame, sizeof(frame), length)));
        CHECK_TRUE(driver.Deliver(frame, 100));
    }

    TEST(PacketRingReceiveTests, ImpossibleHeadsAndLengthsAreProtocolErrors)
    {
        uint8_t frame[PACKET_RING_MAX_FRAME] = {};
        size_t length = 0;

        {
            FakeDriver driver;
            PacketRing ring;
            ring.SetMemory(FakeDriver::area);
            driver.Index(PACKET_RING_RX_HEAD_OFFSET) = PACKET_RING_SLOTS + 1;
            CHECK_EQUAL(PROTOCOL_ERROR, Result(ring.Receive(frame, sizeof(frame), length)));
        }
        {
            FakeDriver driver; //  a head behind the tail
            PacketRing ring;
            ring.SetMemory(FakeDriver::area);
            CHECK_TRUE(driver.Deliver(frame, 60));
            CHECK_EQUAL(SUCCESS, Result(ring.Receive(frame, sizeof(frame), length)));
            driver.Index(PACKET_RING_RX_HEAD_OFFSET) = 0;
            CHECK_EQUAL(PROTOCOL_ERROR, Result(ring.Receive(frame, sizeof(frame), length)));
        }

        const uint16_t bad_lengths[] = {0, PACKET_RING_MIN_FRAME - 1, PACKET_RING_MAX_FRAME + 1, 0xFFFF};

        for (uint16_t bad : bad_lengths)
        {
            FakeDriver driver;
            PacketRing ring;
            ring.SetMemory(FakeDriver::area);
            CHECK_TRUE(driver.Deliver(frame, 60));
            memcpy(driver.Slot(PACKET_RING_RX_OFFSET, 0), &bad, sizeof(bad));
            CHECK_EQUAL(PROTOCOL_ERROR, Result(ring.Receive(frame, sizeof(frame), length)));
            CHECK_EQUAL(0, driver.Index(PACKET_RING_RX_TAIL_OFFSET));
        }
    }

    TEST(PacketRingReceiveTests, ABufferTooSmallLeavesTheFrameWaiting)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[PACKET_RING_MAX_FRAME] = {};
        size_t length = 0;

        ring.SetMemory(FakeDriver::area);
        CHECK_TRUE(driver.Deliver(frame, 200));

        CHECK_EQUAL(BAD_LENGTH, Result(ring.Receive(frame, 199, length)));
        CHECK_EQUAL(SUCCESS, Result(ring.Receive(frame, 200, length)));
        CHECK_EQUAL(200, length);
    }

    TEST(PacketRingReceiveTests, ResetStartsBothRingsAfresh)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[PACKET_RING_MAX_FRAME] = {};
        size_t length = 0;

        ring.SetMemory(FakeDriver::area);
        CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, 60)));
        CHECK_TRUE(driver.Deliver(frame, 60));
        driver.Index(PACKET_RING_RX_HEAD_OFFSET) = 0x1234; //  a dying driver's last word

        ring.Reset();

        CHECK_EQUAL(0, driver.Index(PACKET_RING_TX_HEAD_OFFSET));
        CHECK_EQUAL(0, driver.Index(PACKET_RING_TX_TAIL_OFFSET));
        CHECK_EQUAL(0, driver.Index(PACKET_RING_RX_HEAD_OFFSET));
        CHECK_EQUAL(0, driver.Index(PACKET_RING_RX_TAIL_OFFSET));
        CHECK_EQUAL(EMPTY, Result(ring.Receive(frame, sizeof(frame), length)));
        CHECK_EQUAL(0, ring.TransmitPending());
        CHECK_EQUAL(SUCCESS, Result(ring.Transmit(frame, 60)));
        CHECK_EQUAL(1, driver.Index(PACKET_RING_TX_HEAD_OFFSET));
    }

    TEST(PacketRingReceiveTests, AnEchoingDriverReturnsThousandsOfFramesIntact)
    {
        FakeDriver driver;
        PacketRing ring;
        uint8_t frame[PACKET_RING_MAX_FRAME];
        uint8_t expected[PACKET_RING_MAX_FRAME];
        size_t length = 0;
        uint32_t sent = 0;
        uint32_t received = 0;
        const uint32_t TOTAL = 5000;

        ring.SetMemory(FakeDriver::area);

        while (received < TOTAL)
        {
            //  Up to three frames out, then the driver echoes what it can, then the kernel drains.

            for (uint32_t i = 0; (i < 3) && (sent < TOTAL) && (sent - received < PACKET_RING_SLOTS); i++)
            {
                const size_t frame_length = PACKET_RING_MIN_FRAME + (sent * 7) % (PACKET_RING_MAX_FRAME - PACKET_RING_MIN_FRAME + 1);

                FillFrame(frame, frame_length, sent);

                if (ring.Transmit(frame, frame_length) != PacketRing::Result::SUCCESS)
                {
                    break;
                }

                sent++;
            }

            uint8_t taken[PACKET_RING_MAX_FRAME];
            size_t taken_length;

            while ((taken_length = driver.TakeTransmitted(taken)) != 0)
            {
                CHECK_TRUE(driver.Deliver(taken, static_cast<uint16_t>(taken_length)));
            }

            while (ring.Receive(frame, sizeof(frame), length) == PacketRing::Result::SUCCESS)
            {
                const size_t frame_length = PACKET_RING_MIN_FRAME + (received * 7) % (PACKET_RING_MAX_FRAME - PACKET_RING_MIN_FRAME + 1);

                FillFrame(expected, frame_length, received);
                CHECK_EQUAL(frame_length, length);
                MEMCMP_EQUAL(expected, frame, length);
                received++;
            }
        }

        CHECK_EQUAL(TOTAL, sent);
        CHECK_EQUAL(TOTAL, driver.Index(PACKET_RING_RX_TAIL_OFFSET));
    }
} // namespace
