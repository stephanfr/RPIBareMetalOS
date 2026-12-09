// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The firmware's events: Ethernet frames of type 0x886C on the SDPCM event channel, each a Broadcom header and an
//      event message, then the event's data.  The message's fields are big-endian; the data's own layout is little-
//      endian.  The layout is the one OpenBSD's bwfmreg.h gives (struct bwfm_event).  Pure: host-tested.

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define EVENT_HEADER_SIZE               72      /* Ethernet 14, Broadcom 10, message 48 */
#define EVENT_MASK_LENGTH               16      /* events 0-127, which is all the driver asks for */

#define EVENT_SET_SSID                  0       /* the join's outcome */
#define EVENT_AUTH                      3
#define EVENT_DEAUTH                    5
#define EVENT_DEAUTH_IND                6
#define EVENT_ASSOC                     7
#define EVENT_REASSOC                   9
#define EVENT_DISASSOC                  11
#define EVENT_DISASSOC_IND              12
#define EVENT_LINK                      16      /* flags bit 0: up */
#define EVENT_PSK_SUP                   46      /* the firmware supplicant's state */
#define EVENT_ESCAN_RESULT              69

#define EVENT_FLAG_LINK_UP              0x0001

#define EVENT_STATUS_SUCCESS            0
#define EVENT_STATUS_FAIL               1
#define EVENT_STATUS_TIMEOUT            2
#define EVENT_STATUS_NO_NETWORKS        3
#define EVENT_STATUS_PARTIAL            8       /* an escan result with more to come */

#define EVENT_OK                        0
#define EVENT_NOT_AN_EVENT              -1      /* another ethertype, OUI or subtype */
#define EVENT_MALFORMED                 -2      /* too short, or its data overruns the frame */

typedef struct Event
{
    uint32_t type;                      //  EVENT_*
    uint32_t status;
    uint32_t reason;
    uint16_t flags;
    uint8_t address[6];
    const uint8_t *data;                //  inside the frame
    uint32_t data_length;
} Event;

int EventParse(const uint8_t *frame, uint32_t length, Event *event);

void EventMaskEnable(uint8_t mask[EVENT_MASK_LENGTH], uint32_t type);

#ifdef __cplusplus
}
#endif
