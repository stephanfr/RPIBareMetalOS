// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The driver's side of the packet rings (packet_ring.h) in the channel's data area: frames from the air into the
//      receive ring, and the frames to send out of the transmit ring.  Pure C over the memory, so the host tests
//      compile it as it is.
//
//      FramesAttach(&rings, data);                       //  once the channel is open: picks up the indices as they are
//      FramesPut(&rings, frame, length);                 //  each frame received; post when rings.received > 0
//      while (FramesPeek(&rings, &frame, &length))       //  the frames to send, oldest first
//      {
//          ...send it, or break to try later...
//          FramesConsume(&rings);
//      }

#include <stdint.h>

#include "packet_ring.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define FRAMES_OK                       0
#define FRAMES_FULL                     1       /* too few were taken: dropped */
#define FRAMES_BAD_LENGTH               2

typedef struct FrameStatistics
{
    uint32_t received;                  //  into the receive ring
    uint32_t receive_drops;             //  the ring full, or a length outside 14-1514
    uint32_t bad_slots;                 //  transmit slots with a length outside 14-1514, skipped
    uint32_t bad_heads;                 //  a transmit head more than a ring ahead: the frames skipped
} FrameStatistics;

typedef struct FrameRings
{
    uint8_t *data;                      //  the channel's data area
    uint32_t tx_tail;                   //  ours, as published
    uint32_t rx_head;
    uint32_t received;                  //  since the caller last posted
    FrameStatistics statistics;
} FrameRings;

void FramesAttach(FrameRings *rings, uint8_t *data);

//  From empty rings: a client has attached.

void FramesRestart(FrameRings *rings);

int FramesPut(FrameRings *rings, const uint8_t *frame, uint32_t length);

//  The oldest frame to send, left in its slot until FramesConsume(); 0 when there is none.

int FramesPeek(FrameRings *rings, const uint8_t **frame, uint32_t *length);

void FramesConsume(FrameRings *rings);

#ifdef __cplusplus
}
#endif
