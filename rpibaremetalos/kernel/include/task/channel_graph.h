// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "task/channel_registry.h"

//  Which channels each channel's server calls.  A service that called itself, through others or not, would wait for its own reply
//      until it timed out, so a cycle is refused.

struct ChannelCalls
{
    typedef enum class Visit : uint32_t
    {
        NOT_REACHED = 0,
        REACHED,
        FOLLOWED,
    } Visit;

    ChannelSet calls_;                      //  by the process that serves the channel
    Visit visit_ = Visit::NOT_REACHED;      //  WouldFormCycle()'s own
};

//  True if a process that serves 'served' and calls 'server_calls' would call itself.  A graph has Of(ChannelId), the channel's
//      ChannelCalls, and ForEach(action), for each channel's.  It takes one caller at a time.

template <typename Graph>
constexpr bool WouldFormCycle(Graph &graph, const ChannelSet &served, const ChannelSet &server_calls)
{
    using Visit = ChannelCalls::Visit;

    const auto reach = [&graph](const ChannelSet &channels)
    {
        channels.ForEach([&graph](ChannelId id)
                         {
                             ChannelCalls &channel = graph.Of(id);

                             channel.visit_ = (channel.visit_ == Visit::NOT_REACHED) ? Visit::REACHED : channel.visit_;
                             return true;
                         });
    };

    graph.ForEach([](ChannelCalls &channel) { channel.visit_ = Visit::NOT_REACHED; });
    reach(server_calls);

    for (bool more = true; more;)
    {
        more = false;

        graph.ForEach([&reach, &more](ChannelCalls &channel)
                      {
                          if (channel.visit_ == Visit::REACHED)
                          {
                              channel.visit_ = Visit::FOLLOWED;
                              reach(channel.calls_);
                              more = true;
                          }
                      });
    }

    return !served.ForEach([&graph](ChannelId id) { return graph.Of(id).visit_ == Visit::NOT_REACHED; });
}
