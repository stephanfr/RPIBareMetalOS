// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Who has a NIC's packet rings (packet_ring.h), the kernel or a client, and what the driver tells them.  The frames are
//      the driver's own business.
//
//      RingServerOpen(&server, channel, data, mtu);      //  once the channel is open
//      RingServerShow(&server);                          //  or RingServerSetLink(), but before the first receive
//      RingServerSetLink(&server, mac, link_up);         //  at any time: tells whoever has the rings of a change
//      if (!server.detached) ...                         //  move frames, then RingServerReceived(&server) after a batch
//
//      On PACKET_RING_REQUEST_ATTACH, RingServerAttach(); if it gives 0, the driver starts its positions from 0, then replies.
//      On CHANNEL_CLIENT_EXITED, RingServerClientExited().

#include <stdint.h>

#include "packet_ring.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct RingServer
{
    uint32_t channel;
    uint8_t *data;                      //  the channel's data area
    uint32_t mtu;
    uint8_t mac[PACKET_RING_MAC_LENGTH];
    uint32_t client;                    //  the process attached; 0 while the kernel has the rings
    uint32_t token;
    uint32_t link_up;
    uint32_t link_ups;
    uint32_t told;                      //  the link and the address were told to someone
    uint32_t detached;                  //  the rings are a client's, gone or not attached yet: the driver leaves them alone
} RingServer;

//  With the link down.  Detached if the last driver had a client, which still has the rings.  Shows nothing yet: a client
//      that saw no token before RingServerRestore() would attach again.

void RingServerOpen(RingServer *server, uint32_t channel, uint8_t *data, uint32_t mtu);

void RingServerShow(const RingServer *server);

void RingServerSetLink(RingServer *server, const uint8_t *mac, uint32_t link_up);

//  There are frames to take.

void RingServerReceived(const RingServer *server);

//  0, or -1 with nothing changed.

int32_t RingServerAttach(RingServer *server, uint32_t client, uint32_t token);

//  Only a driver that starts afresh goes back to the kernel's side.

void RingServerClientExited(RingServer *server, uint32_t client);

//  What a swap passes on.  A driver whose device is reset in between passes nothing, and its client attaches again.

typedef struct RingServerState
{
    uint32_t client;
    uint32_t token;
    uint32_t link_up;
    uint32_t link_ups;
    uint32_t detached;
} RingServerState;

RingServerState RingServerSave(const RingServer *server);

//  Between RingServerOpen() and what shows the status.  0, or -1 with nothing changed if the state makes no sense.

int32_t RingServerRestore(RingServer *server, const RingServerState *state);

#ifdef __cplusplus
}
#endif
