// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  BCDC, the firmware's control protocol inside SDPCM: a command header (the command, its length, flags carrying the
//      request id, and the firmware's status) before each control request and its reply, and a 4-byte header before
//      each event and data frame.  Variables ("iovars") travel as "name\0value" through GET_VAR and SET_VAR.  Pure C,
//      so the host tests compile it as it is.  The layout and command numbers are OpenBSD's (bwfmreg.h).

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define BCDC_HEADER_SIZE                16
#define BCDC_DATA_HEADER_SIZE           4

#define BCDC_COMMAND_GET_VERSION        1
#define BCDC_COMMAND_UP                 2
#define BCDC_COMMAND_SET_INFRA          20
#define BCDC_COMMAND_SET_SSID           26
#define BCDC_COMMAND_SET_PASSIVE_SCAN   49
#define BCDC_COMMAND_DISASSOC           52
#define BCDC_COMMAND_SET_PM             86
#define BCDC_COMMAND_GET_RSSI           127
#define BCDC_COMMAND_SET_SCAN_CHANNEL_TIME  185
#define BCDC_COMMAND_SET_SCAN_UNASSOC_TIME  187
#define BCDC_COMMAND_SET_SCAN_PASSIVE_TIME  258
#define BCDC_COMMAND_GET_VAR            262
#define BCDC_COMMAND_SET_VAR            263
#define BCDC_COMMAND_SET_WSEC_PMK       268

#define BCDC_OK                         0
#define BCDC_TOO_SHORT                  -1
#define BCDC_TOO_LONG                   -2      /* doesn't fit the caller's buffer */

typedef struct BcdcReply
{
    uint32_t command;
    uint16_t id;
    int error;                          //  the firmware refused the request
    int32_t status;                     //  its reason, when it did
    const uint8_t *payload;
    uint32_t payload_length;            //  what the header says, cut to what arrived
} BcdcReply;

//  A command and its 'length' bytes of data into 'out'; the bytes written.  'out' holds BCDC_HEADER_SIZE + length.

uint32_t BcdcWriteCommand(uint8_t *out, uint32_t command, int set, uint16_t id, const uint8_t *data, uint32_t length);

//  GET_VAR or SET_VAR for 'name', with 'value_length' bytes of value: for a get, the room for the answer, zeroed when
//      'value' is null.  The bytes written, or 0 if they don't fit 'capacity'.

uint32_t BcdcWriteVariable(uint8_t *out, uint32_t capacity, int set, uint16_t id, const char *name, const uint8_t *value,
                           uint32_t value_length);

int BcdcParseReply(const uint8_t *data, uint32_t length, BcdcReply *reply);

//  The data header before a frame sent: protocol version 2, best-effort priority, the primary interface, no padding.
//      BCDC_DATA_HEADER_SIZE bytes.

uint32_t BcdcWriteDataHeader(uint8_t *out);

//  Where an event or data frame's payload starts, past the data header and the padding it names.

int BcdcDataPayload(const uint8_t *data, uint32_t length, uint32_t *offset);

#ifdef __cplusplus
}
#endif
