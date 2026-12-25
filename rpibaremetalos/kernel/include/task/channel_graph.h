// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <array>

#include "task/channel_registry.h"

//  Which channels each channel's server calls, by ChannelId.  A service that called itself, through others or not, would
//      wait for its own reply until it timed out, so a cycle is refused.

using ChannelCallGraph = minstd::array<ChannelCapabilities, static_cast<size_t>(ChannelId::COUNT)>;

//  'from', and every channel their servers call in turn.

constexpr ChannelCapabilities ReachableChannels(const ChannelCallGraph &calls, ChannelCapabilities from)
{
    ChannelCapabilities reached = from;

    for (;;)
    {
        ChannelCapabilities next = reached;

        for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
        {
            if ((reached & CapabilityFor(static_cast<ChannelId>(id))) != 0)
            {
                next |= calls[id];
            }
        }

        if (next == reached)
        {
            return reached;
        }

        reached = next;
    }
}

//  True if 'id', served by a process that calls 'server_calls', would call itself.

constexpr bool WouldFormCycle(const ChannelCallGraph &calls, ChannelId id, ChannelCapabilities server_calls)
{
    return (ReachableChannels(calls, server_calls) & CapabilityFor(id)) != 0;
}
