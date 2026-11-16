// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "events.h"

#define ETHERTYPE_OFFSET                12
#define ETHERTYPE_BROADCOM_EVENT        0x886C
#define OUI_OFFSET                      19
#define SUBTYPE_OFFSET                  22
#define SUBTYPE_EVENT                   1
#define MESSAGE_OFFSET                  24

static uint16_t Big16(const uint8_t *at)
{
    return (uint16_t)(((uint32_t)at[0] << 8) | at[1]);
}

static uint32_t Big32(const uint8_t *at)
{
    return ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | at[3];
}

int EventParse(const uint8_t *frame, uint32_t length, Event *event)
{
    if (length < EVENT_HEADER_SIZE)
    {
        return EVENT_MALFORMED;
    }

    if ((Big16(frame + ETHERTYPE_OFFSET) != ETHERTYPE_BROADCOM_EVENT) || (frame[OUI_OFFSET] != 0x00) || (frame[OUI_OFFSET + 1] != 0x10) ||
        (frame[OUI_OFFSET + 2] != 0x18) || (Big16(frame + SUBTYPE_OFFSET) != SUBTYPE_EVENT))
    {
        return EVENT_NOT_AN_EVENT;
    }

    const uint8_t *message = frame + MESSAGE_OFFSET;
    const uint32_t data_length = Big32(message + 20);

    if (data_length > length - EVENT_HEADER_SIZE)
    {
        return EVENT_MALFORMED;
    }

    event->flags = Big16(message + 2);
    event->type = Big32(message + 4);
    event->status = Big32(message + 8);
    event->reason = Big32(message + 12);

    for (uint32_t i = 0; i < 6; i++)
    {
        event->address[i] = message[24 + i];
    }

    event->data = frame + EVENT_HEADER_SIZE;
    event->data_length = data_length;

    return EVENT_OK;
}

void EventMaskEnable(uint8_t mask[EVENT_MASK_LENGTH], uint32_t type)
{
    if (type < EVENT_MASK_LENGTH * 8)
    {
        mask[type / 8] |= (uint8_t)(1u << (type % 8));
    }
}
