// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <minimaltcpip.h>

#include "uapi/packet_ring.h"

static_assert((PACKET_RING_SLOTS & (PACKET_RING_SLOTS - 1)) == 0, "the slot count is a power of two");
static_assert(minimaltcpip::ethernet_frame::CAPACITY >= PACKET_RING_MAX_FRAME, "any frame in a slot fits an ethernet_frame");
static_assert(PACKET_RING_FRAME_OFFSET + PACKET_RING_MAX_FRAME <= PACKET_RING_SLOT_SIZE, "a frame fits its slot");
static_assert(PACKET_RING_DATA_SIZE <= CHANNEL_DATA_MAX, "the rings fit a channel's data area");

//  The side of a channel's packet rings (uapi/packet_ring.h) that isn't the driver's, the kernel's or a client's: it fills
//      the transmit ring and empties the receive ring.  The caller serializes the calls.
//
//  The driver may write the memory at any time.  Its indices are read once per call and checked against this side's
//      own, which are kept here and only published to the memory; a slot's length is read once and checked, and its
//      frame copied out before the caller sees it.

class PacketRing
{
public:
    typedef enum class Result : uint32_t
    {
        SUCCESS = 0,
        EMPTY,          //  nothing to receive
        FULL,           //  no room to transmit
        BAD_LENGTH,     //  the caller's: a frame outside PACKET_RING_MIN_FRAME..MAX_FRAME
        PROTOCOL_ERROR, //  the driver's: an impossible index or slot length
    } Result;

    //  The channel's data area, PACKET_RING_DATA_SIZE bytes or more.  Resets the rings.

    void SetMemory(uint8_t *data_area)
    {
        area_ = data_area;
        Reset();
    }

    //  The same for a client the driver has just attached: it has already reset the indices in the memory.

    void Attached(uint8_t *data_area)
    {
        area_ = data_area;
        tx_head_ = 0;
        rx_tail_ = 0;
    }

    //  Only while no driver serves the channel.

    void Reset()
    {
        tx_head_ = 0;
        rx_tail_ = 0;

        if (area_ != nullptr)
        {
            __atomic_store_n(Index(PACKET_RING_TX_HEAD_OFFSET), 0, __ATOMIC_RELEASE);
            __atomic_store_n(Index(PACKET_RING_TX_TAIL_OFFSET), 0, __ATOMIC_RELEASE);
            __atomic_store_n(Index(PACKET_RING_RX_HEAD_OFFSET), 0, __ATOMIC_RELEASE);
            __atomic_store_n(Index(PACKET_RING_RX_TAIL_OFFSET), 0, __ATOMIC_RELEASE);
            __atomic_store_n(Index(PACKET_RING_STATUS_OFFSET + offsetof(PacketRingStatus, token)), 0, __ATOMIC_RELEASE);
        }
    }

    Result Transmit(const minimaltcpip::ethernet_frame &frame)
    {
        const size_t length = frame.length();

        if ((length < PACKET_RING_MIN_FRAME) || (length > PACKET_RING_MAX_FRAME))
        {
            return Result::BAD_LENGTH;
        }

        const uint32_t pending = tx_head_ - __atomic_load_n(Index(PACKET_RING_TX_TAIL_OFFSET), __ATOMIC_ACQUIRE);

        if (pending > PACKET_RING_SLOTS)
        {
            return Result::PROTOCOL_ERROR;
        }

        if (pending == PACKET_RING_SLOTS)
        {
            return Result::FULL;
        }

        uint8_t *slot = Slot(PACKET_RING_TX_OFFSET, tx_head_);
        const uint16_t slot_length = static_cast<uint16_t>(length);

        memcpy(slot, &slot_length, sizeof(slot_length));
        memcpy(slot + PACKET_RING_FRAME_OFFSET, frame.bytes().data(), length);

        tx_head_++;
        __atomic_store_n(Index(PACKET_RING_TX_HEAD_OFFSET), tx_head_, __ATOMIC_RELEASE);

        return Result::SUCCESS;
    }

    Result Receive(minimaltcpip::ethernet_frame &frame)
    {
        const uint32_t waiting = __atomic_load_n(Index(PACKET_RING_RX_HEAD_OFFSET), __ATOMIC_ACQUIRE) - rx_tail_;

        if (waiting > PACKET_RING_SLOTS)
        {
            return Result::PROTOCOL_ERROR;
        }

        if (waiting == 0)
        {
            return Result::EMPTY;
        }

        const uint8_t *slot = Slot(PACKET_RING_RX_OFFSET, rx_tail_);
        const uint16_t slot_length = __atomic_load_n(reinterpret_cast<const uint16_t *>(slot), __ATOMIC_RELAXED);

        if ((slot_length < PACKET_RING_MIN_FRAME) || (slot_length > PACKET_RING_MAX_FRAME))
        {
            return Result::PROTOCOL_ERROR;
        }

        frame = minimaltcpip::ethernet_frame(minstd::byte_view(slot + PACKET_RING_FRAME_OFFSET, slot_length));

        rx_tail_++;
        __atomic_store_n(Index(PACKET_RING_RX_TAIL_OFFSET), rx_tail_, __ATOMIC_RELEASE);

        return Result::SUCCESS;
    }

    //  Frames the driver has posted that Receive() hasn't taken; PACKET_RING_SLOTS + 1 if its index is impossible.

    uint32_t ReceiveWaiting() const
    {
        const uint32_t waiting = __atomic_load_n(Index(PACKET_RING_RX_HEAD_OFFSET), __ATOMIC_ACQUIRE) - rx_tail_;

        return (waiting > PACKET_RING_SLOTS) ? PACKET_RING_SLOTS + 1 : waiting;
    }

    //  Frames the driver hasn't taken yet; PACKET_RING_SLOTS + 1 if its index is impossible.

    uint32_t TransmitPending() const
    {
        const uint32_t pending = tx_head_ - __atomic_load_n(Index(PACKET_RING_TX_TAIL_OFFSET), __ATOMIC_ACQUIRE);

        return (pending > PACKET_RING_SLOTS) ? PACKET_RING_SLOTS + 1 : pending;
    }

private:
    uint8_t *area_ = nullptr;
    uint32_t tx_head_ = 0;
    uint32_t rx_tail_ = 0;

    uint32_t *Index(uint32_t offset) const
    {
        return reinterpret_cast<uint32_t *>(area_ + offset);
    }

    uint8_t *Slot(uint32_t ring_offset, uint32_t count) const
    {
        return area_ + ring_offset + (count & (PACKET_RING_SLOTS - 1)) * PACKET_RING_SLOT_SIZE;
    }
};
