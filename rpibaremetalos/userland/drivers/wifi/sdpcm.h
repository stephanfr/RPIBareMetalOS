// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  SDPCM, the framing on the chip's function 2: a hardware header (the frame's length and its complement), then a
//      software header (sequence, channel, the offset of the payload, and the firmware's credit window).  Pure C, so
//      the host tests compile it as it is.  The layout is OpenBSD's (if_bwfm_sdio.h).
//
//  The firmware takes frames whose sequence numbers lie inside its window: SdpcmCanSend(next, max) before each one.

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define SDPCM_HEADER_SIZE               12
#define SDPCM_BLOCK_SIZE                512     /* function 2's block size, which frames longer than it pad to */

#define SDPCM_CHANNEL_CONTROL           0
#define SDPCM_CHANNEL_EVENT             1
#define SDPCM_CHANNEL_DATA              2
#define SDPCM_CHANNEL_GLOM              3

#define SDPCM_OK                        0
#define SDPCM_EMPTY                     1       /* an all-zero header: the chip has no frame */
#define SDPCM_BAD_CHECKSUM              -1
#define SDPCM_BAD_LENGTH                -2
#define SDPCM_BAD_OFFSET                -3

typedef struct SdpcmHeader
{
    uint32_t length;                    //  the whole frame, headers included
    uint8_t sequence;
    uint8_t channel;
    uint8_t next_length;                //  of the next frame, in units of 16 bytes
    uint8_t data_offset;                //  of the payload, from the frame's start
    uint8_t flow_control;
    uint8_t max_sequence;               //  the credit window's end
} SdpcmHeader;

//  The headers for a payload of 'payload_length' bytes already at frame + SDPCM_HEADER_SIZE, and the zero padding
//      after it; the number of bytes to send.  'frame' must hold that many.

uint32_t SdpcmWriteFrame(uint8_t *frame, uint32_t payload_length, uint8_t sequence, uint8_t channel);

//  The length SdpcmWriteFrame() sends for a frame of 'length' bytes: to 4, or to whole blocks past one block.

uint32_t SdpcmPaddedLength(uint32_t length);

//  The headers at 'frame'.  SDPCM_EMPTY for an all-zero one; an error for a length that disagrees with its complement
//      or is under the headers or over 'max_length'.

int SdpcmParseHeader(const uint8_t *frame, uint32_t max_length, SdpcmHeader *header);

//  The payload's offset and length in a frame whose header parsed; SDPCM_BAD_OFFSET for an offset inside the headers
//      or past the frame.

int SdpcmPayload(const SdpcmHeader *header, uint32_t *offset, uint32_t *length);

//  Whether a frame with sequence 'next' fits the firmware's window ending at 'max_sequence'.

int SdpcmCanSend(uint8_t next, uint8_t max_sequence);

#ifdef __cplusplus
}
#endif
