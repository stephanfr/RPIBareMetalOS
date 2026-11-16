// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "bcdc.h"

#define FLAG_ERROR                      0x1
#define FLAG_SET                        0x2
#define FLAG_ID_SHIFT                   16

static uint32_t Load32(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

static void Store32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
    at[2] = (uint8_t)(value >> 16);
    at[3] = (uint8_t)(value >> 24);
}

uint32_t BcdcWriteCommand(uint8_t *out, uint32_t command, int set, uint16_t id, const uint8_t *data, uint32_t length)
{
    Store32(out, command);
    Store32(out + 4, length);
    Store32(out + 8, (set ? FLAG_SET : 0) | ((uint32_t)id << FLAG_ID_SHIFT));
    Store32(out + 12, 0);

    for (uint32_t i = 0; i < length; i++)
    {
        out[BCDC_HEADER_SIZE + i] = (data != 0) ? data[i] : 0;
    }

    return BCDC_HEADER_SIZE + length;
}

uint32_t BcdcWriteVariable(uint8_t *out, uint32_t capacity, int set, uint16_t id, const char *name, const uint8_t *value,
                           uint32_t value_length)
{
    uint32_t name_length = 0;

    while (name[name_length] != '\0')
    {
        name_length++;
    }

    const uint32_t length = name_length + 1 + value_length;

    if ((capacity < BCDC_HEADER_SIZE) || (length > capacity - BCDC_HEADER_SIZE))
    {
        return 0;
    }

    uint8_t *payload = out + BCDC_HEADER_SIZE;

    for (uint32_t i = 0; i <= name_length; i++)
    {
        payload[i] = (uint8_t)name[i];
    }

    for (uint32_t i = 0; i < value_length; i++)
    {
        payload[name_length + 1 + i] = (value != 0) ? value[i] : 0;
    }

    return BcdcWriteCommand(out, set ? BCDC_COMMAND_SET_VAR : BCDC_COMMAND_GET_VAR, set, id, payload, length);
}

int BcdcParseReply(const uint8_t *data, uint32_t length, BcdcReply *reply)
{
    if (length < BCDC_HEADER_SIZE)
    {
        return BCDC_TOO_SHORT;
    }

    const uint32_t declared = Load32(data + 4);
    const uint32_t flags = Load32(data + 8);
    const uint32_t arrived = length - BCDC_HEADER_SIZE;

    reply->command = Load32(data);
    reply->id = (uint16_t)(flags >> FLAG_ID_SHIFT);
    reply->error = (flags & FLAG_ERROR) != 0;
    reply->status = (int32_t)Load32(data + 12);
    reply->payload = data + BCDC_HEADER_SIZE;
    reply->payload_length = (declared < arrived) ? declared : arrived;

    return BCDC_OK;
}

#define DATA_FLAGS_VERSION_2            0x20

uint32_t BcdcWriteDataHeader(uint8_t *out)
{
    out[0] = DATA_FLAGS_VERSION_2;
    out[1] = 0;
    out[2] = 0;
    out[3] = 0;

    return BCDC_DATA_HEADER_SIZE;
}

int BcdcDataPayload(const uint8_t *data, uint32_t length, uint32_t *offset)
{
    if (length < BCDC_DATA_HEADER_SIZE)
    {
        return BCDC_TOO_SHORT;
    }

    const uint32_t start = BCDC_DATA_HEADER_SIZE + (uint32_t)data[3] * 4;

    if (start > length)
    {
        return BCDC_TOO_SHORT;
    }

    *offset = start;

    return BCDC_OK;
}
