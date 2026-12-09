// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The running firmware's bus: SDPCM frames through function 2, and control requests (BCDC) over them, one at a time.
//      Polled: BusPoll() reads the SDIO core's interrupt status and drains the frames it announces.  A control request
//      polls until its reply arrives, so frames keep being drained while it waits.  Events go to the bus's event
//      handler and data frames to its data handler, from inside BusPoll() and so from inside a control request: neither
//      handler may make one.  A data frame is sent only inside the firmware's credit window: BusSendData() doesn't wait.

#include <stdint.h>

#include "backplane.h"
#include "bcdc.h"
#include "sdio.h"
#include "sdpcm.h"

#define BUS_MAX_FRAME                   2048    /* longer frames are read off the chip and dropped */
#define BUS_BUFFER_SIZE                 (BUS_MAX_FRAME + SDPCM_BLOCK_SIZE)
#define BUS_MAX_CONTROL                 (BUS_MAX_FRAME - SDPCM_HEADER_SIZE - BCDC_HEADER_SIZE)

#define BUS_OK                          0
#define BUS_FAILED                      -1      /* an SDIO transfer failed */
#define BUS_TIMED_OUT                   -2      /* no reply, or no credit to send */
#define BUS_REFUSED                     -3      /* the firmware answered with an error */
#define BUS_TOO_LONG                    -4

//  Why a frame was dropped as bad.

#define BUS_BAD_HEADER                  0       /* its SDPCM header didn't parse: the read was terminated */
#define BUS_BAD_OFFSET                  1       /* the header's data offset lies outside the frame */
#define BUS_BAD_DATA_HEADER             2       /* an event or data frame too short for its BCDC header */
#define BUS_BAD_CHANNEL                 3
#define BUS_BAD_LENGTH                  4       /* longer than BUS_MAX_FRAME: read and dropped */
#define BUS_BAD_SUPERFRAME              5       /* its frames total too much: the read was terminated */
#define BUS_BAD_REASONS                 6

#define BUS_BAD_FRAME_KEPT              64

typedef struct BusStatistics
{
    uint32_t frames_sent;
    uint32_t frames_received;
    uint32_t control_replies;
    uint32_t stale_replies;             //  to a request already given up on
    uint32_t events;
    uint32_t data_frames;               //  received
    uint32_t data_sent;
    uint32_t superframes;
    uint32_t credit_frames;             //  headers alone, carrying max_sequence
    uint32_t bad_frames;
    uint32_t bad_by_reason[BUS_BAD_REASONS];
    uint32_t unprompted_failures;       //  reads with no frame announced that failed
    uint32_t timeouts;
} BusStatistics;

//  An event's or a data frame's Ethernet frame, past its data header, valid only for the call.

typedef void (*BusFrameHandler)(void *context, const uint8_t *frame, uint32_t length);

typedef struct Bus
{
    Sdio *sdio;
    Backplane *backplane;
    uint32_t sdio_core;                 //  the SDIO device core's registers
    uint32_t frame_window;              //  function 2 transfers go through chipcommon's window
    uint8_t tx_sequence;
    uint8_t max_sequence;               //  the firmware's credit window, from the last frame it sent
    uint16_t next_id;
    int awaiting;
    uint16_t awaited_id;
    int replied;
    uint32_t reply_length;
    int more_frames;                    //  the last drain stopped at its limit
    uint32_t last_bad_reason;           //  BUS_BAD_*
    uint32_t last_bad_length;           //  the bytes read of it
    uint8_t last_bad_frame[BUS_BAD_FRAME_KEPT];     //  its first bytes, zero past last_bad_length
    uint32_t mailbox;                   //  the last host mailbox data, for diagnosis
    uint32_t interrupt_status;          //  what the last poll found the chip raising: 0 for nothing
    BusFrameHandler event_handler;
    void *event_context;
    BusFrameHandler data_handler;
    void *data_context;
    BusStatistics statistics;
    uint32_t transmit[BUS_BUFFER_SIZE / 4];
    uint32_t receive[BUS_BUFFER_SIZE / 4];
    uint32_t reply[BUS_MAX_FRAME / 4];
} Bus;

void BusInitialize(Bus *bus, Sdio *sdio, Backplane *backplane, uint32_t sdio_core, uint32_t chipcommon);

void BusSetEventHandler(Bus *bus, BusFrameHandler handler, void *context);
void BusSetDataHandler(Bus *bus, BusFrameHandler handler, void *context);

int BusPoll(Bus *bus);

//  A command with 'length' bytes of data; up to 'answer_capacity' bytes of the reply's data into 'answer', when given.
//      BUS_REFUSED leaves the firmware's status in *status.

int BusCommand(Bus *bus, uint32_t command, int set, const uint8_t *data, uint32_t length, uint8_t *answer, uint32_t answer_capacity,
               int32_t *status, uint32_t timeout_ms);

//  GET_VAR into 'value', 'length' bytes; SET_VAR from it.

//  Whether the firmware's credit window has room for a frame now.

int BusCanSend(const Bus *bus);

//  An Ethernet frame on the data channel: BUS_TIMED_OUT at once, sending nothing, when the window is closed.

int BusSendData(Bus *bus, const uint8_t *frame, uint32_t length);

int BusGetVariable(Bus *bus, const char *name, uint8_t *value, uint32_t length, int32_t *status, uint32_t timeout_ms);
int BusSetVariable(Bus *bus, const char *name, const uint8_t *value, uint32_t length, int32_t *status, uint32_t timeout_ms);
