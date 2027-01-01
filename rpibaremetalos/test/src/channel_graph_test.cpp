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

    ChannelSet Only(ChannelId id)
    {
        return ChannelSet{id};
    }

    void SetCalls(ChannelCallGraph &graph, ChannelId server, const ChannelSet &calls)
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

        CHECK_TRUE(ReachableChannels(graph, ChannelSet()) == ChannelSet());
        CHECK_TRUE(ReachableChannels(graph, Only(A)) == Only(A));

        SetCalls(graph, A, Only(B));
        SetCalls(graph, B, Only(C));

        CHECK_TRUE(ReachableChannels(graph, Only(A)) == (Only(A) | Only(B) | Only(C)));
        CHECK_TRUE(ReachableChannels(graph, Only(B)) == (Only(B) | Only(C)));
        CHECK_TRUE(ReachableChannels(graph, Only(C)) == Only(C));
    }

    TEST(ChannelGraphTests, AServerThatWouldCallItselfIsACycle)
    {
        ChannelCallGraph graph = {};

        CHECK_TRUE(WouldFormCycle(graph, Only(A), Only(A)));

        SetCalls(graph, A, Only(B));
        SetCalls(graph, B, Only(C));

        CHECK_TRUE(WouldFormCycle(graph, Only(C), Only(A)));
        CHECK_TRUE(WouldFormCycle(graph, Only(C), Only(B)));
        CHECK_TRUE(WouldFormCycle(graph, Only(B), Only(A)));
    }

    TEST(ChannelGraphTests, SharedServersAreNotACycle)
    {
        ChannelCallGraph graph = {};

        SetCalls(graph, A, Only(C));

        CHECK_FALSE(WouldFormCycle(graph, Only(C), ChannelSet()));
        CHECK_FALSE(WouldFormCycle(graph, Only(B), Only(C)));
        CHECK_FALSE(WouldFormCycle(graph, Only(B), Only(A) | Only(C)));
    }

    TEST(ChannelGraphTests, AProcessThatServesTwoChannelsIsACycleIfEitherIsReached)
    {
        const ChannelId D = static_cast<ChannelId>(3);
        ChannelCallGraph graph = {};

        SetCalls(graph, A, Only(B));
        SetCalls(graph, D, Only(B));

        const ChannelSet served{A, C};

        CHECK_FALSE(WouldFormCycle(graph, served, ChannelSet()));
        CHECK_FALSE(WouldFormCycle(graph, served, Only(B)));
        CHECK_FALSE(WouldFormCycle(graph, served, Only(D)));
        CHECK_FALSE(WouldFormCycle(graph, served, Only(B) | Only(D)));
        CHECK_TRUE(WouldFormCycle(graph, served, Only(A)));
        CHECK_TRUE(WouldFormCycle(graph, served, Only(C)));
        CHECK_TRUE(WouldFormCycle(graph, served, Only(B) | Only(C)));
        CHECK_TRUE(WouldFormCycle(graph, served, Only(A) | Only(C) | Only(D)));
    }
}
