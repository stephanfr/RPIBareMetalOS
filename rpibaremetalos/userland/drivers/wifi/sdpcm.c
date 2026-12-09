// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "sdpcm.h"

#define HARDWARE_HEADER_SIZE            4

static uint32_t Load16(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8);
}

static void Store16(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
}

uint32_t SdpcmPaddedLength(uint32_t length)
{
    if ((length > SDPCM_BLOCK_SIZE) && ((length % SDPCM_BLOCK_SIZE) != 0))
    {
        return (length + SDPCM_BLOCK_SIZE - 1) / SDPCM_BLOCK_SIZE * SDPCM_BLOCK_SIZE;
    }

    return (length + 3) & ~3u;
}

uint32_t SdpcmWriteFrame(uint8_t *frame, uint32_t payload_length, uint8_t sequence, uint8_t channel)
{
    const uint32_t length = SDPCM_HEADER_SIZE + payload_length;
    const uint32_t padded = SdpcmPaddedLength(length);

    Store16(frame, length);
    Store16(frame + 2, ~length);
    frame[4] = sequence;
    frame[5] = channel;
    frame[6] = 0;                       //  next length
    frame[7] = SDPCM_HEADER_SIZE;       //  data offset
    frame[8] = 0;                       //  flow control
    frame[9] = 0;                       //  max sequence: only the firmware's counts
    frame[10] = 0;
    frame[11] = 0;

    for (uint32_t i = length; i < padded; i++)
    {
        frame[i] = 0;
    }

    return padded;
}

int SdpcmParseHeader(const uint8_t *frame, uint32_t max_length, SdpcmHeader *header)
{
    const uint32_t length = Load16(frame);
    const uint32_t check = Load16(frame + 2);

    if ((length == 0) && (check == 0))
    {
        return SDPCM_EMPTY;
    }

    if ((length ^ check) != 0xFFFF)
    {
        return SDPCM_BAD_CHECKSUM;
    }

    if ((length < SDPCM_HEADER_SIZE) || (length > max_length))
    {
        return SDPCM_BAD_LENGTH;
    }

    header->length = length;
    header->sequence = frame[HARDWARE_HEADER_SIZE];
    header->channel = frame[HARDWARE_HEADER_SIZE + 1] & 0x0F;
    header->next_length = frame[HARDWARE_HEADER_SIZE + 2];
    header->data_offset = frame[HARDWARE_HEADER_SIZE + 3];
    header->flow_control = frame[HARDWARE_HEADER_SIZE + 4];
    header->max_sequence = frame[HARDWARE_HEADER_SIZE + 5];

    return SDPCM_OK;
}

int SdpcmPayload(const SdpcmHeader *header, uint32_t *offset, uint32_t *length)
{
    if ((header->data_offset < SDPCM_HEADER_SIZE) || (header->data_offset > header->length))
    {
        return SDPCM_BAD_OFFSET;
    }

    *offset = header->data_offset;
    *length = header->length - header->data_offset;

    return SDPCM_OK;
}

//  The window is open while max_sequence lies ahead of 'next' by 1-127, modulo 256.

int SdpcmCanSend(uint8_t next, uint8_t max_sequence)
{
    const uint8_t ahead = (uint8_t)(max_sequence - next);

    return (ahead != 0) && ((ahead & 0x80) == 0);
}
