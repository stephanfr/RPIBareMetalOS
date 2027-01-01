// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The client that has a NIC's packet rings (packet_ring.h), and what the driver tells it.  The frames are the driver's own
//      business.
//
//      RingServerOpen(&server, channel, data, mtu);      //  once the channel is open
//      RingServerShow(&server);                          //  or RingServerSetLink(), but before the first receive
//      RingServerSetLink(&server, mac, link_up);         //  at any time: tells the client of a change
//      if (server.client != 0) ...                       //  move frames, then RingServerNotify(&server) after a batch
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
    uint32_t client;                    //  the process attached; 0 for none, when the driver leaves the rings alone
    uint32_t token;
    uint32_t link_up;
    uint32_t link_ups;
} RingServer;

//  With the link down and no client.  Shows nothing yet: a client that saw no token before RingServerRestore() would attach
//      again.

void RingServerOpen(RingServer *server, uint32_t channel, uint8_t *data, uint32_t mtu);

void RingServerShow(const RingServer *server);

void RingServerSetLink(RingServer *server, const uint8_t *mac, uint32_t link_up);

//  The client, if there is one, that there are frames to take.

void RingServerNotify(const RingServer *server);

//  0, or -1 with nothing changed.

int32_t RingServerAttach(RingServer *server, uint32_t client, uint32_t token);

void RingServerClientExited(RingServer *server, uint32_t client);

//  What a swap passes on.  A driver whose device is reset in between passes nothing, and its client attaches again.

typedef struct RingServerState
{
    uint32_t client;
    uint32_t token;
    uint32_t link_up;
    uint32_t link_ups;
} RingServerState;

RingServerState RingServerSave(const RingServer *server);

//  Between RingServerOpen() and what shows the status.  0, or -1 with nothing changed if the state makes no sense.

int32_t RingServerRestore(RingServer *server, const RingServerState *state);

#ifdef __cplusplus
}
#endif
