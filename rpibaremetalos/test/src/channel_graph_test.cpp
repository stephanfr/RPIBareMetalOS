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

    constexpr ChannelId D = static_cast<ChannelId>(3);

    //  As the kernel has it: what each channel's server calls, by the channel's id.

    class CallGraph
    {
    public:
        ChannelCalls &Of(ChannelId id)
        {
            return channels_[static_cast<size_t>(id)];
        }

        template <typename Action>
        void ForEach(Action &&action)
        {
            for (ChannelCalls &channel : channels_)
            {
                action(channel);
            }
        }

    private:
        ChannelCalls channels_[4];
    };

    void SetCalls(CallGraph &graph, ChannelId server, const ChannelSet &calls)
    {
        graph.Of(server).calls_ = calls;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelGraphTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelGraphTests, ACycleElsewhereEndsTheSearchAndIsNotTheCallers)
    {
        CallGraph graph;

        SetCalls(graph, A, Only(B));
        SetCalls(graph, B, Only(A));

        CHECK_FALSE(WouldFormCycle(graph, Only(C), Only(A)));
        CHECK_FALSE(WouldFormCycle(graph, Only(C), Only(A) | Only(D)));
        CHECK_TRUE(WouldFormCycle(graph, Only(A), Only(B)));
    }

    TEST(ChannelGraphTests, WhatOneSearchReachedIsForgottenByTheNext)
    {
        CallGraph graph;

        SetCalls(graph, A, Only(B) | Only(C));

        CHECK_TRUE(WouldFormCycle(graph, Only(C), Only(A)));
        CHECK_FALSE(WouldFormCycle(graph, Only(C), Only(B)));

        SetCalls(graph, A, Only(B));

        CHECK_FALSE(WouldFormCycle(graph, Only(C), Only(A)));
    }

    TEST(ChannelGraphTests, AServerThatWouldCallItselfIsACycle)
    {
        CallGraph graph;

        CHECK_TRUE(WouldFormCycle(graph, Only(A), Only(A)));

        SetCalls(graph, A, Only(B));
        SetCalls(graph, B, Only(C));

        CHECK_TRUE(WouldFormCycle(graph, Only(C), Only(A)));
        CHECK_TRUE(WouldFormCycle(graph, Only(C), Only(B)));
        CHECK_TRUE(WouldFormCycle(graph, Only(B), Only(A)));
    }

    TEST(ChannelGraphTests, SharedServersAreNotACycle)
    {
        CallGraph graph;

        SetCalls(graph, A, Only(C));

        CHECK_FALSE(WouldFormCycle(graph, Only(C), ChannelSet()));
        CHECK_FALSE(WouldFormCycle(graph, Only(B), Only(C)));
        CHECK_FALSE(WouldFormCycle(graph, Only(B), Only(A) | Only(C)));
    }

    TEST(ChannelGraphTests, AProcessThatServesTwoChannelsIsACycleIfEitherIsReached)
    {
        CallGraph graph;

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
