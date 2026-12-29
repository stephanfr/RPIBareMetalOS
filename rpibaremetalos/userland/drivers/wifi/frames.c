// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "frames.h"

static volatile uint32_t *Index(const FrameRings *rings, uint32_t offset)
{
    return (volatile uint32_t *)(rings->data + offset);
}

static uint8_t *Slot(const FrameRings *rings, uint32_t ring_offset, uint32_t count)
{
    return rings->data + ring_offset + (count & (PACKET_RING_SLOTS - 1)) * PACKET_RING_SLOT_SIZE;
}

static int GoodLength(uint32_t length)
{
    return (length >= PACKET_RING_MIN_FRAME) && (length <= PACKET_RING_MAX_FRAME);
}

void FramesAttach(FrameRings *rings, uint8_t *data)
{
    rings->data = data;
    rings->tx_tail = __atomic_load_n(Index(rings, PACKET_RING_TX_TAIL_OFFSET), __ATOMIC_ACQUIRE);
    rings->rx_head = __atomic_load_n(Index(rings, PACKET_RING_RX_HEAD_OFFSET), __ATOMIC_ACQUIRE);
    rings->received = 0;
    rings->statistics.received = 0;
    rings->statistics.receive_drops = 0;
    rings->statistics.bad_slots = 0;
    rings->statistics.bad_heads = 0;
}

void FramesRestart(FrameRings *rings)
{
    rings->tx_tail = 0;
    rings->rx_head = 0;
    rings->received = 0;
}

int FramesPut(FrameRings *rings, const uint8_t *frame, uint32_t length)
{
    if (!GoodLength(length))
    {
        rings->statistics.receive_drops++;
        return FRAMES_BAD_LENGTH;
    }

    if ((rings->rx_head - __atomic_load_n(Index(rings, PACKET_RING_RX_TAIL_OFFSET), __ATOMIC_ACQUIRE)) >= PACKET_RING_SLOTS)
    {
        rings->statistics.receive_drops++;
        return FRAMES_FULL;
    }

    uint8_t *slot = Slot(rings, PACKET_RING_RX_OFFSET, rings->rx_head);

    *(volatile uint16_t *)slot = (uint16_t)length;

    for (uint32_t i = 0; i < length; i++)
    {
        slot[PACKET_RING_FRAME_OFFSET + i] = frame[i];
    }

    rings->rx_head++;
    rings->received++;
    rings->statistics.received++;
    __atomic_store_n(Index(rings, PACKET_RING_RX_HEAD_OFFSET), rings->rx_head, __ATOMIC_RELEASE);

    return FRAMES_OK;
}

int FramesPeek(FrameRings *rings, const uint8_t **frame, uint32_t *length)
{
    const uint32_t head = __atomic_load_n(Index(rings, PACKET_RING_TX_HEAD_OFFSET), __ATOMIC_ACQUIRE);

    if (head - rings->tx_tail > PACKET_RING_SLOTS)
    {
        rings->statistics.bad_heads++;
        rings->tx_tail = head;
        __atomic_store_n(Index(rings, PACKET_RING_TX_TAIL_OFFSET), rings->tx_tail, __ATOMIC_RELEASE);
        return 0;
    }

    while (rings->tx_tail != head)
    {
        const uint8_t *slot = Slot(rings, PACKET_RING_TX_OFFSET, rings->tx_tail);
        const uint32_t slot_length = *(const volatile uint16_t *)slot;

        if (GoodLength(slot_length))
        {
            *frame = slot + PACKET_RING_FRAME_OFFSET;
            *length = slot_length;
            return 1;
        }

        rings->statistics.bad_slots++;
        FramesConsume(rings);
    }

    return 0;
}

void FramesConsume(FrameRings *rings)
{
    rings->tx_tail++;
    __atomic_store_n(Index(rings, PACKET_RING_TX_TAIL_OFFSET), rings->tx_tail, __ATOMIC_RELEASE);
}
