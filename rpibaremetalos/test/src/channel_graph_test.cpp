// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "task/channel_graph.h"

namespace
{
    constexpr ChannelId A = static_cast<ChannelId>(0);
    constexpr ChannelId B = static_cast<ChannelId>(1);
    constexpr ChannelId C = static_cast<ChannelId>(2);

    void SetCalls(ChannelCallGraph &graph, ChannelId server, ChannelCapabilities calls)
    {
        graph[static_cast<size_t>(server)] = calls;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelGraphTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelGraphTests, ReachesEveryChannelCalledInTurn)
    {
        ChannelCallGraph graph = {};

        CHECK_EQUAL(NO_CHANNEL_CAPABILITIES, ReachableChannels(graph, NO_CHANNEL_CAPABILITIES));
        CHECK_EQUAL(CapabilityFor(A), ReachableChannels(graph, CapabilityFor(A)));

        SetCalls(graph, A, CapabilityFor(B));
        SetCalls(graph, B, CapabilityFor(C));

        CHECK_EQUAL(CapabilityFor(A) | CapabilityFor(B) | CapabilityFor(C), ReachableChannels(graph, CapabilityFor(A)));
        CHECK_EQUAL(CapabilityFor(B) | CapabilityFor(C), ReachableChannels(graph, CapabilityFor(B)));
    }

    TEST(ChannelGraphTests, AServerThatWouldCallItselfIsACycle)
    {
        ChannelCallGraph graph = {};

        CHECK_TRUE(WouldFormCycle(graph, A, CapabilityFor(A)));

        SetCalls(graph, A, CapabilityFor(B));
        SetCalls(graph, B, CapabilityFor(C));

        CHECK_TRUE(WouldFormCycle(graph, C, CapabilityFor(A)));
        CHECK_TRUE(WouldFormCycle(graph, C, CapabilityFor(B)));
        CHECK_TRUE(WouldFormCycle(graph, B, CapabilityFor(A)));
    }

    TEST(ChannelGraphTests, SharedServersAreNotACycle)
    {
        ChannelCallGraph graph = {};

        SetCalls(graph, A, CapabilityFor(C));

        CHECK_FALSE(WouldFormCycle(graph, C, NO_CHANNEL_CAPABILITIES));
        CHECK_FALSE(WouldFormCycle(graph, B, CapabilityFor(C)));
        CHECK_FALSE(WouldFormCycle(graph, B, CapabilityFor(A) | CapabilityFor(C)));
    }
}
