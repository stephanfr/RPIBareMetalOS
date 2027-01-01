// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <array>

#include "task/channel_registry.h"

//  Which channels each channel's server calls, by ChannelId.  A service that called itself, through others or not, would
//      wait for its own reply until it timed out, so a cycle is refused.

using ChannelCallGraph = minstd::array<ChannelSet, static_cast<size_t>(ChannelId::COUNT)>;

//  'from', and every channel their servers call in turn.

constexpr ChannelSet ReachableChannels(const ChannelCallGraph &calls, const ChannelSet &from)
{
    ChannelSet reached = from;

    for (;;)
    {
        ChannelSet next = reached;

        reached.ForEach([&calls, &next](ChannelId id)
                        {
                            next = next | calls[static_cast<size_t>(id)];
                            return true;
                        });

        if (next == reached)
        {
            return reached;
        }

        reached = next;
    }
}

//  True if a process that serves 'served' and calls 'server_calls' would call itself.

constexpr bool WouldFormCycle(const ChannelCallGraph &calls, const ChannelSet &served, const ChannelSet &server_calls)
{
    const ChannelSet reached = ReachableChannels(calls, server_calls);

    return !served.ForEach([&reached](ChannelId id) { return !reached.Contains(id); });
}
