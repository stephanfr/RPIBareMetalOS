// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "ring_server.h"

#include "system_calls.h"

static volatile PacketRingStatus *Shown(const RingServer *server)
{
    return (volatile PacketRingStatus *)(server->data + PACKET_RING_STATUS_OFFSET);
}

void RingServerShow(const RingServer *server)
{
    volatile PacketRingStatus *status = Shown(server);
    const uint32_t writing = status->sequence | 1;

    status->sequence = writing;
    __atomic_thread_fence(__ATOMIC_RELEASE);

    status->token = server->token;
    status->link_up = server->link_up;
    status->mtu = server->mtu;
    status->link_ups = server->link_ups;

    for (uint32_t i = 0; i < PACKET_RING_MAC_LENGTH; i++)
    {
        status->mac[i] = server->mac[i];
    }

    __atomic_store_n(&status->sequence, writing + 1, __ATOMIC_RELEASE);
}

static void PostToKernel(const RingServer *server, uint32_t link_up)
{
    PacketRingStatusPost post = {PACKET_RING_POST_STATUS, link_up, server->mtu, {0}, {0}};

    for (uint32_t i = 0; i < PACKET_RING_MAC_LENGTH; i++)
    {
        post.mac[i] = server->mac[i];
    }

    sc_ChannelPost(server->channel, &post, sizeof(post));
}

static void ClearIndex(const RingServer *server, uint32_t offset)
{
    __atomic_store_n((volatile uint32_t *)(server->data + offset), 0, __ATOMIC_RELEASE);
}

void RingServerOpen(RingServer *server, uint32_t channel, uint8_t *data, uint32_t mtu)
{
    server->channel = channel;
    server->data = data;
    server->mtu = mtu;
    server->client = 0;
    server->token = 0;
    server->link_up = 0;
    server->link_ups = 0;
    server->told = 0;
    server->detached = (Shown(server)->token != 0) ? 1 : 0;

    for (uint32_t i = 0; i < PACKET_RING_MAC_LENGTH; i++)
    {
        server->mac[i] = 0;
    }
}

void RingServerSetLink(RingServer *server, const uint8_t *mac, uint32_t link_up)
{
    uint32_t changed = !server->told || (link_up != server->link_up);

    for (uint32_t i = 0; i < PACKET_RING_MAC_LENGTH; i++)
    {
        changed |= (mac[i] != server->mac[i]);
        server->mac[i] = mac[i];
    }

    if (!changed)
    {
        return;
    }

    server->link_ups += (link_up && !server->link_up) ? 1 : 0;
    server->link_up = link_up;
    server->told = 1;
    RingServerShow(server);

    if (server->client != 0)
    {
        sc_ChannelNotify(server->channel, server->client);
    }
    else if (!server->detached)
    {
        PostToKernel(server, link_up);
    }
}

void RingServerReceived(const RingServer *server)
{
    const PacketRingReceivedPost post = {PACKET_RING_POST_RECEIVED};

    if (server->client != 0)
    {
        sc_ChannelNotify(server->channel, server->client);
    }
    else if (!server->detached)
    {
        sc_ChannelPost(server->channel, &post, sizeof(post));
    }
}

//  The kernel is told that the link is down before anything in the rings changes, so it leaves them alone.

int32_t RingServerAttach(RingServer *server, uint32_t client, uint32_t token)
{
    if ((token == 0) || (client == CHANNEL_KERNEL_CLIENT) || ((server->client != 0) && (server->client != client)))
    {
        return -1;
    }

    if ((server->client == 0) && !server->detached)
    {
        PostToKernel(server, 0);
    }

    server->client = client;
    server->token = token;
    server->detached = 0;

    ClearIndex(server, PACKET_RING_TX_HEAD_OFFSET);
    ClearIndex(server, PACKET_RING_TX_TAIL_OFFSET);
    ClearIndex(server, PACKET_RING_RX_HEAD_OFFSET);
    ClearIndex(server, PACKET_RING_RX_TAIL_OFFSET);

    RingServerShow(server);

    return 0;
}

void RingServerClientExited(RingServer *server, uint32_t client)
{
    if ((client != 0) && (client == server->client))
    {
        server->client = 0;
        server->token = 0;
        server->detached = 1;
        RingServerShow(server);
    }
}

RingServerState RingServerSave(const RingServer *server)
{
    const RingServerState state = {server->client, server->token, server->link_up, server->link_ups, server->detached};

    return state;
}

int32_t RingServerRestore(RingServer *server, const RingServerState *state)
{
    if (((state->client == 0) != (state->token == 0)) || (state->link_up > 1) || (state->detached > 1) || (state->detached && (state->client != 0)))
    {
        return -1;
    }

    server->client = state->client;
    server->token = state->token;
    server->link_up = state->link_up;
    server->link_ups = state->link_ups;
    server->detached = state->detached;

    return 0;
}
