// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Channels, as a driver process sees them.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//  A channel carries requests from its callers, the kernel or other processes, to the driver serving it, one at a time,
//      and the driver's replies back.
//      sc_ChannelOpen(name, &handle, &page, &data_size) makes the caller the channel's driver for as long as it lives,
//      and maps the channel's memory at 'page', read-write and never executable.  A channel has one driver at a time;
//      opening it again from that driver returns the same answers.
//
//  A handle is the process's own number for a channel its record grants it, served or called, and means nothing in another.
//
//  The memory is a control page, holding the request and the reply, then the channel's data area, data_size bytes
//      at page + CHANNEL_DATA_OFFSET, for bulk data in either direction: a block driver's sectors, say.  Some channels
//      have none.
//
//  sc_ChannelReceive(handle, timeout, &data_length) blocks for the next request and returns its length.  The request
//      is at page + CHANNEL_REQUEST_OFFSET, and data_length bytes the kernel sent with it are at the start of the
//      data area; data_length may be 0 (a null pointer) when the driver doesn't need it.  The driver writes its reply
//      at page + CHANNEL_REPLY_OFFSET, and any data for the kernel at the start of the data area, then calls
//      sc_ChannelReply(handle, length, data_length) before it receives again.  A caller that gives up doesn't free the
//      driver from replying: that reply returns CHANNEL_ABANDONED and is dropped.  One longer than the caller has room for
//      returns CHANNEL_TOO_LONG, to the caller too, which gets none of it.  Either way the request is answered.
//
//      sc_ChannelOpen("test-echo", &channel, &page, &data_size);
//      for (;;) { int length = sc_ChannelReceive(channel, CHANNEL_WAIT_FOREVER, &in); ...; sc_ChannelReply(channel, n, out); }
//
//  A receive returns CHANNEL_EVENT instead of a request when the kernel signals the channel, or when an interrupt
//      routed to it fires (sc_InterruptRoute, user_devices.h).  Events merge, so the driver checks every source of them
//      each time: a channel's own protocol says what the kernel's signal means.
//
//  A process that calls a channel is its client.  sc_ChannelConnect(name, &handle, &data_size) makes the caller one for
//      as long as it lives; the channel needn't have a driver yet.  sc_ChannelCall(handle, &call) sends one request and
//      waits for the reply.  The kernel copies both ways between the client's memory and the channel's, which a client
//      never maps.
//
//      ChannelClientCall call = {.request = &question, .request_length = sizeof(question), .reply = &answer,
//                                .reply_capacity = sizeof(answer), .timeout_microseconds = 1000000};
//      if (sc_ChannelCall(handle, &call) == CHANNEL_SUCCESS) { ... call.reply_length ... }
//
//  A client whose call timed out after CHANNEL_HUNG_US or more may take the driver for hung: sc_ServerRestart(handle) has it
//      killed and started again, and calls wait for its successor.  One restart for each such call, or CHANNEL_NOT_PERMITTED,
//      as without 'restart-server' on the channel's line of the client's record.
//
//  A driver with clients receives with sc_ChannelReceiveFrom(handle, timeout, &from).  from.client is the process id of
//      the request's sender, set by the kernel, or CHANNEL_KERNEL_CLIENT.  When a client exits, for any reason, one
//      receive returns CHANNEL_CLIENT_EXITED with its id, after its last request: the driver frees what it kept for it.
//      It may be a client that never called this driver.  Process ids are not reused.
//
//  What a client may ask for is in its signed record (program_record.h), and the server enforces it.  sc_ChannelClientGrant(handle,
//      client, buffer, capacity, &length) gives the client's lines for the channel as its record has them, ProgramRecordEntry after
//      ProgramRecordEntry, but for the kernel's own attributes.  They never change while the client lives.  CHANNEL_FROM_KERNEL is the
//      answer for the kernel's own request, which nothing limits, while the driver has it.  For any other answer, refuse the request:
//      CHANNEL_NO_CLIENT if the client is gone, CHANNEL_TOO_LONG, with the length needed, if the buffer is too small.
//
//  A process has a word of pending events, a bit per channel it is a client of: CHANNEL_EVENT_BIT(handle).  A bit is set when
//      the channel's driver calls sc_ChannelNotify(handle, client), when that driver exits, and at its successor's first
//      receive.  Events merge, and don't say which it was: the client looks.  sc_EventWait(timeout, &events) returns
//      CHANNEL_SUCCESS with the word, and clears it.  A client that serves a channel itself waits in its receive instead,
//      which returns CHANNEL_EVENT; sc_EventWait(EVENT_NO_WAIT, &events) then says what for.
//
//  A channel with packet rings (packet_ring.h) can share them with one client, whose record has 'rings' on the channel's
//      line.  sc_ChannelMapRings(handle, &data) maps them
//      read-write: 'data' is where the data area would start, but only the part from PACKET_RING_INDICES_OFFSET on is there.
//      On such a channel the client calls sc_ChannelNotify(handle, CHANNEL_SERVER) to signal the driver, and with
//      'restart-server' may restart a driver that breaks the rings' protocol, at any time, with sc_ServerRestart(handle).
//
//  sc_ChannelPost(handle, message, length) hands the kernel a message of at most CHANNEL_POST_MAX bytes, from the
//      driver's own memory, without waiting: a device's input, say.  Only channels whose protocol defines posts take
//      them.

#include <stdint.h>

#define CHANNEL_SUCCESS             0
#define CHANNEL_NOT_FOUND           -1      /* no channel of that name */
#define CHANNEL_NOT_PERMITTED       -2      /* not granted to the caller, or limited in a way the server doesn't understand */
#define CHANNEL_BUSY                -3      /* another process serves it */
#define CHANNEL_BAD_ADDRESS         -4
#define CHANNEL_INVALID_HANDLE      -5      /* not a channel the caller serves, or is a client of */
#define CHANNEL_TIMED_OUT           -6
#define CHANNEL_NO_MEMORY           -7      /* the channel could not be mapped, or the client recorded */
#define CHANNEL_TOO_LONG            -8      /* a message or data longer than the channel or the caller takes */
#define CHANNEL_NOT_SERVING         -9      /* a reply with no request received */
#define CHANNEL_REPLY_PENDING       -10     /* a receive before replying to the last request */
#define CHANNEL_ABANDONED           -11     /* the caller gave up before the reply */
#define CHANNEL_NO_SERVER           -12     /* to callers: no driver serves the channel */
#define CHANNEL_SERVER_EXITED       -13     /* to callers: the driver exited holding the request */
#define CHANNEL_INTERRUPTED         -14     /* the process is being killed, so never sees it */
#define CHANNEL_EVENT               -15     /* not a failure: from sc_ChannelReceive, an event in place of a request */
#define CHANNEL_NO_LISTENER         -16     /* sc_ChannelPost on a channel that takes no posts */
#define CHANNEL_CLIENT_EXITED       -17     /* not a failure: from sc_ChannelReceiveFrom, a client is gone */
#define CHANNEL_CYCLE               -18     /* serving it would have the caller's requests come back to itself */
#define CHANNEL_QUIESCE             -19     /* not a failure: from a receive, the driver is to hand over (program_swap.h) */
#define CHANNEL_NO_CLIENT           -20     /* no such process is a client of the channel */
#define CHANNEL_FROM_KERNEL         -21     /* not a failure: from sc_ChannelClientGrant, the kernel sent the request */

#define PROGRAM_MAX_CHANNELS        56      /* that one program serves and calls: its handles are below this */
#define CHANNEL_NAME_LENGTH         32      /* including the terminating NUL */
#define CHANNEL_POST_MAX            512
#define CHANNEL_WAIT_FOREVER        0       /* a receive's or a client call's timeout */
#define CHANNEL_HUNG_US             10000000
#define CHANNEL_KERNEL_CLIENT       0       /* no process has this id */
#define CHANNEL_SERVER              0       /* to sc_ChannelNotify, from a client: the channel's driver */

#define CHANNEL_EVENT_BIT(handle)   (1ULL << (handle))
#define EVENT_NO_WAIT               0xFFFFFFFFFFFFFFFFULL   /* to sc_EventWait: CHANNEL_TIMED_OUT at once if there is none */

//  The control page.  Requests and replies are messages: headers and status, at most CHANNEL_MESSAGE_MAX bytes.

#define CHANNEL_CONTROL_SIZE        0x1000
#define CHANNEL_MESSAGE_MAX         0x800
#define CHANNEL_REQUEST_OFFSET      0x000
#define CHANNEL_REPLY_OFFSET        0x800

//  The data area follows the control page; a channel's is a whole number of pages, at most CHANNEL_DATA_MAX bytes.

#define CHANNEL_DATA_OFFSET         CHANNEL_CONTROL_SIZE
#define CHANNEL_DATA_MAX            0x3F000

//  For testing the channel calls: `test drivers` sends hello.bin requests on it.  It has a 64 KB data area.

#define CHANNEL_NAME_TEST_ECHO      "test-echo"
#define CHANNEL_NAME_TEST_BOOT      "test-boot"
#define CHANNEL_NAME_TEST_LATE      "test-late"
#define TEST_ECHO_SCOPE             "test-scope"    /* an attribute its server understands, and gives no meaning */
#define TEST_LATE_DATA_SIZE         0x2000          /* as its record has it */

#ifndef __ASSEMBLER__

typedef struct ChannelClientCall
{
    const void *request;
    uint64_t request_length;
    void *reply;
    uint64_t reply_capacity;
    const void *data_out;               /* to the driver, at most the channel's data size */
    uint64_t data_out_length;
    void *data_in;                      /* from the driver */
    uint64_t data_in_capacity;
    uint64_t timeout_microseconds;

    uint64_t reply_length;              /* set by the kernel, as is the next */
    uint64_t data_in_length;
} ChannelClientCall;

typedef struct ChannelRequest
{
    uint64_t data_length;
    uint32_t client;
    uint32_t reserved;
} ChannelRequest;

#endif
