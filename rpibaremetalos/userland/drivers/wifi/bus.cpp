// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "bus.h"

#include "system_calls.h"
#include "user_string.h"

//  The SDIO device core's registers and the function 1 frame controls, as OpenBSD's if_bwfm_sdio.h and Circle name
//      them.

#define SDIO_INT_STATUS                 0x020
#define SDIO_TO_SB_MAILBOX              0x040
#define SDIO_TO_HOST_MAILBOX_DATA       0x04C

#define INT_HOST_MAILBOX_MASK           0x000000F0u
#define INT_FRAME_INDICATION            0x00000040u
#define INT_HOST_MAILBOX                0x00000080u
#define INT_CHIP_ACTIVE                 0x20000000u
#define TO_SB_MAILBOX_INT_ACK           0x2
#define MAILBOX_NAK_HANDLED             0x1

#define FUNCTION_FRAMES                 2
#define FRAME_ADDRESS(window)           (((window) & 0x7FFF) | 0x8000)

#define FRAME_CONTROL                   0x1000D
#define FRAME_CONTROL_READ_TERMINATE    0x01
#define READ_FRAME_COUNT_LOW            0x1001B
#define READ_FRAME_COUNT_HIGH           0x1001C
#define TERMINATE_POLLS                 100

#define DRAIN_LIMIT                     32
#define MAX_SUPERFRAME                  0x10000
#define POLL_US                         1000

static uint8_t *Bytes(uint32_t *words)
{
    return (uint8_t *)words;
}

void BusInitialize(Bus *bus, Sdio *sdio, Backplane *backplane, uint32_t sdio_core, uint32_t chipcommon)
{
    memset(bus, 0, sizeof(*bus));

    bus->sdio = sdio;
    bus->backplane = backplane;
    bus->sdio_core = sdio_core;
    bus->frame_window = chipcommon;

    //  One frame of credit until the firmware says how many it takes: OpenBSD's start.

    bus->tx_sequence = 0xFF;
    bus->max_sequence = 0;
}

void BusSetEventHandler(Bus *bus, BusFrameHandler handler, void *context)
{
    bus->event_handler = handler;
    bus->event_context = context;
}

void BusSetDataHandler(Bus *bus, BusFrameHandler handler, void *context)
{
    bus->data_handler = handler;
    bus->data_context = context;
}

static int ReadFrames(Bus *bus, uint32_t *buffer, uint32_t length)
{
    if ((BackplaneSelectWindow(bus->backplane, bus->frame_window) != SDHCI_OK) ||
        (bus->sdio->Read(FUNCTION_FRAMES, FRAME_ADDRESS(bus->frame_window), false, buffer, length) != SDHCI_OK))
    {
        bus->sdio->Abort(FUNCTION_FRAMES);
        return BUS_FAILED;
    }

    return BUS_OK;
}

static void CountBad(Bus *bus, uint32_t reason, uint32_t length)
{
    bus->statistics.bad_frames++;
    bus->statistics.bad_by_reason[reason]++;
    bus->last_bad_reason = reason;
    bus->last_bad_length = length;

    memset(bus->last_bad_frame, 0, sizeof(bus->last_bad_frame));
    memcpy(bus->last_bad_frame, bus->receive, (length < BUS_BAD_FRAME_KEPT) ? length : BUS_BAD_FRAME_KEPT);
}

//  After a header that makes no sense the chip's read side is out of step: end the frame, and wait for it to empty.

static void TerminateRead(Bus *bus)
{
    uint8_t count;

    if (BackplaneWriteRegister(bus->backplane, FRAME_CONTROL, FRAME_CONTROL_READ_TERMINATE) != SDHCI_OK)
    {
        return;
    }

    for (uint32_t poll = 0; poll < TERMINATE_POLLS; poll++)
    {
        if ((BackplaneReadRegister(bus->backplane, READ_FRAME_COUNT_HIGH, &count) == SDHCI_OK) && (count == 0) &&
            (BackplaneReadRegister(bus->backplane, READ_FRAME_COUNT_LOW, &count) == SDHCI_OK) && (count == 0))
        {
            return;
        }
    }
}

//  Reads 'length' bytes (a multiple of 4) and drops them, a block at a time.

static int Discard(Bus *bus, uint32_t length)
{
    while (length > 0)
    {
        const uint32_t piece = (length < SDPCM_BLOCK_SIZE) ? length : SDPCM_BLOCK_SIZE;

        if (ReadFrames(bus, bus->receive, piece) != BUS_OK)
        {
            return BUS_FAILED;
        }

        length -= piece;
    }

    return BUS_OK;
}

//  A superframe's payload lists the lengths of the frames that follow it: they are read and dropped.

static void DropSuperframe(Bus *bus, uint32_t header_length, const uint8_t *lengths, uint32_t count)
{
    uint32_t total = 0;

    bus->statistics.superframes++;

    for (uint32_t i = 0; i < count; i++)
    {
        total += (uint32_t)lengths[2 * i] | ((uint32_t)lengths[2 * i + 1] << 8);
    }

    if (total > MAX_SUPERFRAME)
    {
        CountBad(bus, BUS_BAD_SUPERFRAME, header_length);
        TerminateRead(bus);
        return;
    }

    Discard(bus, (total + 3) & ~3u);
}

static void Deliver(Bus *bus, const SdpcmHeader *header)
{
    const uint8_t *frame = Bytes(bus->receive);
    uint32_t offset;
    uint32_t length;
    BcdcReply reply;

    if (SdpcmPayload(header, &offset, &length) != SDPCM_OK)
    {
        CountBad(bus, BUS_BAD_OFFSET, header->length);
        return;
    }

    //  The firmware hands back credit with a bare header, while the host sends faster than it acknowledges.

    if (length == 0)
    {
        bus->statistics.credit_frames++;
        return;
    }

    switch (header->channel)
    {
    case SDPCM_CHANNEL_CONTROL:
        if ((BcdcParseReply(frame + offset, length, &reply) != BCDC_OK) || !bus->awaiting || (reply.id != bus->awaited_id))
        {
            bus->statistics.stale_replies++;
            return;
        }

        memcpy(bus->reply, frame + offset, length);
        bus->reply_length = length;
        bus->replied = 1;
        bus->statistics.control_replies++;
        break;

    case SDPCM_CHANNEL_EVENT:
    case SDPCM_CHANNEL_DATA:
    {
        const int event = (header->channel == SDPCM_CHANNEL_EVENT);
        const BusFrameHandler handler = event ? bus->event_handler : bus->data_handler;
        uint32_t start;

        if (event)
        {
            bus->statistics.events++;
        }
        else
        {
            bus->statistics.data_frames++;
        }

        if (BcdcDataPayload(frame + offset, length, &start) != BCDC_OK)
        {
            CountBad(bus, BUS_BAD_DATA_HEADER, header->length);
        }
        else if (handler != 0)
        {
            handler(event ? bus->event_context : bus->data_context, frame + offset + start, length - start);
        }
        break;
    }

    case SDPCM_CHANNEL_GLOM:
        DropSuperframe(bus, header->length, frame + offset, length / 2);
        break;

    default:
        CountBad(bus, BUS_BAD_CHANNEL, header->length);
        break;
    }
}

//  One frame off the chip: BUS_OK with it delivered, SDPCM_EMPTY when there was none, or an error.  Its header is read
//      first, then the rest: the firmware leaves the header's next-frame length at zero, so nothing gives the length
//      sooner.

static int ReceiveFrame(Bus *bus)
{
    SdpcmHeader header;

    if (ReadFrames(bus, bus->receive, SDPCM_HEADER_SIZE) != BUS_OK)
    {
        return BUS_FAILED;
    }

    const int parsed = SdpcmParseHeader(Bytes(bus->receive), 0xFFFF, &header);

    if (parsed == SDPCM_EMPTY)
    {
        return SDPCM_EMPTY;
    }

    if (parsed != SDPCM_OK)
    {
        CountBad(bus, BUS_BAD_HEADER, SDPCM_HEADER_SIZE);
        TerminateRead(bus);
        return BUS_FAILED;
    }

    bus->max_sequence = header.max_sequence;
    bus->statistics.frames_received++;

    const uint32_t rest = ((header.length + 3) & ~3u) - SDPCM_HEADER_SIZE;

    if (header.length > BUS_MAX_FRAME)
    {
        CountBad(bus, BUS_BAD_LENGTH, SDPCM_HEADER_SIZE);
        return Discard(bus, rest);
    }

    if ((rest > 0) && (ReadFrames(bus, bus->receive + SDPCM_HEADER_SIZE / 4, rest) != BUS_OK))
    {
        return BUS_FAILED;
    }

    Deliver(bus, &header);

    return BUS_OK;
}

int BusPoll(Bus *bus)
{
    uint32_t status;

    if (BackplaneRead32(bus->backplane, bus->sdio_core + SDIO_INT_STATUS, &status) != SDHCI_OK)
    {
        return BUS_FAILED;
    }

    status &= INT_HOST_MAILBOX_MASK | INT_CHIP_ACTIVE;
    bus->interrupt_status = status;

    if ((status != 0) && (BackplaneWrite32(bus->backplane, bus->sdio_core + SDIO_INT_STATUS, status) != SDHCI_OK))
    {
        return BUS_FAILED;
    }

    if ((status & INT_HOST_MAILBOX) != 0)
    {
        if ((BackplaneRead32(bus->backplane, bus->sdio_core + SDIO_TO_HOST_MAILBOX_DATA, &bus->mailbox) != SDHCI_OK) ||
            (BackplaneWrite32(bus->backplane, bus->sdio_core + SDIO_TO_SB_MAILBOX, TO_SB_MAILBOX_INT_ACK) != SDHCI_OK))
        {
            return BUS_FAILED;
        }

        if ((bus->mailbox & MAILBOX_NAK_HANDLED) != 0)
        {
            status |= INT_FRAME_INDICATION;
        }
    }

    //  Frames are read on every poll, announced or not: an indication raised while the chip is still queueing isn't
    //      raised again, and those frames would wait for the next.  A chip with nothing to send gives an all-zero
    //      header, and an unannounced read that fails is counted, not fatal.

    const int prompted = ((status & INT_FRAME_INDICATION) != 0) || bus->more_frames;

    uint32_t drained = 0;
    int result = BUS_OK;

    while ((drained < DRAIN_LIMIT) && ((result = ReceiveFrame(bus)) == BUS_OK))
    {
        drained++;
    }

    bus->more_frames = (drained == DRAIN_LIMIT);

    if ((result == BUS_FAILED) && !prompted)
    {
        bus->statistics.unprompted_failures++;
        return BUS_OK;
    }

    return (result == BUS_FAILED) ? BUS_FAILED : BUS_OK;
}

static int SendFrame(Bus *bus, uint32_t payload_length, uint8_t channel, uint32_t timeout_ms)
{
    for (uint32_t waited = 0; !SdpcmCanSend(bus->tx_sequence, bus->max_sequence); waited++)
    {
        if ((waited >= timeout_ms) || (BusPoll(bus) == BUS_FAILED))
        {
            bus->statistics.timeouts++;
            return BUS_TIMED_OUT;
        }

        sc_Sleep(POLL_US);
    }

    const uint32_t length = SdpcmWriteFrame(Bytes(bus->transmit), payload_length, bus->tx_sequence, channel);

    if ((BackplaneSelectWindow(bus->backplane, bus->frame_window) != SDHCI_OK) ||
        (bus->sdio->Write(FUNCTION_FRAMES, FRAME_ADDRESS(bus->frame_window), false, bus->transmit, length) != SDHCI_OK))
    {
        bus->sdio->Abort(FUNCTION_FRAMES);
        return BUS_FAILED;
    }

    bus->tx_sequence++;
    bus->statistics.frames_sent++;

    return BUS_OK;
}

int BusCanSend(const Bus *bus)
{
    return SdpcmCanSend(bus->tx_sequence, bus->max_sequence);
}

int BusSendData(Bus *bus, const uint8_t *frame, uint32_t length)
{
    if (length > BUS_MAX_FRAME - SDPCM_HEADER_SIZE - BCDC_DATA_HEADER_SIZE)
    {
        return BUS_TOO_LONG;
    }

    if (!BusCanSend(bus))
    {
        return BUS_TIMED_OUT;
    }

    uint8_t *payload = Bytes(bus->transmit) + SDPCM_HEADER_SIZE;
    const uint32_t header = BcdcWriteDataHeader(payload);

    memcpy(payload + header, frame, length);

    const int result = SendFrame(bus, header + length, SDPCM_CHANNEL_DATA, 0);

    if (result == BUS_OK)
    {
        bus->statistics.data_sent++;
    }

    return result;
}

//  The control message of 'length' bytes already at transmit + SDPCM_HEADER_SIZE, with request id 'id'.

static int Exchange(Bus *bus, uint32_t length, uint16_t id, uint8_t *answer, uint32_t answer_capacity, int32_t *status,
                    uint32_t timeout_ms)
{
    BcdcReply reply;

    bus->awaiting = 1;
    bus->awaited_id = id;
    bus->replied = 0;

    int result = SendFrame(bus, length, SDPCM_CHANNEL_CONTROL, timeout_ms);

    for (uint32_t waited = 0; (result == BUS_OK) && !bus->replied; waited++)
    {
        if (waited >= timeout_ms)
        {
            bus->statistics.timeouts++;
            result = BUS_TIMED_OUT;
            break;
        }

        if (BusPoll(bus) == BUS_FAILED)
        {
            result = BUS_FAILED;
            break;
        }

        if (!bus->replied)
        {
            sc_Sleep(POLL_US);
        }
    }

    bus->awaiting = 0;

    if (result != BUS_OK)
    {
        return result;
    }

    BcdcParseReply(Bytes(bus->reply), bus->reply_length, &reply);

    if (reply.error)
    {
        if (status != 0)
        {
            *status = reply.status;
        }

        return BUS_REFUSED;
    }

    if (answer != 0)
    {
        const uint32_t copied = (reply.payload_length < answer_capacity) ? reply.payload_length : answer_capacity;

        memset(answer, 0, answer_capacity);
        memcpy(answer, reply.payload, copied);
    }

    return BUS_OK;
}

int BusCommand(Bus *bus, uint32_t command, int set, const uint8_t *data, uint32_t length, uint8_t *answer, uint32_t answer_capacity,
               int32_t *status, uint32_t timeout_ms)
{
    if (length > BUS_MAX_CONTROL)
    {
        return BUS_TOO_LONG;
    }

    const uint16_t id = bus->next_id++;
    const uint32_t message = BcdcWriteCommand(Bytes(bus->transmit) + SDPCM_HEADER_SIZE, command, set, id, data, length);

    return Exchange(bus, message, id, answer, answer_capacity, status, timeout_ms);
}

static int Variable(Bus *bus, int set, const char *name, uint8_t *value, uint32_t length, int32_t *status, uint32_t timeout_ms)
{
    const uint16_t id = bus->next_id++;
    const uint32_t message = BcdcWriteVariable(Bytes(bus->transmit) + SDPCM_HEADER_SIZE, BUS_MAX_FRAME - SDPCM_HEADER_SIZE, set, id, name,
                                               set ? value : 0, length);

    if (message == 0)
    {
        return BUS_TOO_LONG;
    }

    return Exchange(bus, message, id, set ? 0 : value, set ? 0 : length, status, timeout_ms);
}

int BusGetVariable(Bus *bus, const char *name, uint8_t *value, uint32_t length, int32_t *status, uint32_t timeout_ms)
{
    return Variable(bus, 0, name, value, length, status, timeout_ms);
}

int BusSetVariable(Bus *bus, const char *name, const uint8_t *value, uint32_t length, int32_t *status, uint32_t timeout_ms)
{
    return Variable(bus, 1, name, (uint8_t *)value, length, status, timeout_ms);
}
