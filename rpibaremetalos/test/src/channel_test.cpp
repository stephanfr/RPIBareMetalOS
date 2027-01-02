// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "fake_wait_policy.h"

#include "heaps.h"
#include "single_block_memory_heap"
#include "record_builder.h"
#include "task/basic_channel.h"
#include "task/basic_event_set.h"

#include <string.h>

extern minstd::single_block_memory_heap __os_dynamic_heap_core;

namespace
{
    using fake_wait::FakeTask;
    using fake_wait::FakeWaitPolicy;

    using Channel = task::BasicChannel<FakeWaitPolicy>;

    constexpr uint32_t DRIVER = 7;
    constexpr uint32_t OTHER_DRIVER = 8;
    constexpr minstd::chrono::microseconds TIMEOUT(1000);
    constexpr size_t DATA_SIZE = 0x4000;

    //  A is the kernel caller and B the driver; C is a second caller.

    FakeTask a('A'), b('B'), c('C');

    alignas(16) uint8_t page[CHANNEL_DATA_OFFSET + DATA_SIZE];

    Channel *channel = nullptr;

    //  What the hooks saw, acting as the driver or as C.

    int received = 0;
    int receive_while_serving = 0;
    int replied = 0;
    int c_called = 0;
    size_t data_received = 0;

    //  The driver's reply to a request: each byte plus one.

    size_t Answer(size_t length)
    {
        for (size_t i = 0; i < length; i++)
        {
            page[CHANNEL_REPLY_OFFSET + i] = static_cast<uint8_t>(page[CHANNEL_REQUEST_OFFSET + i] + 1);
        }

        return length;
    }

    void Reset(Channel &under_test)
    {
        FakeWaitPolicy::Reset();

        FakeTask *const tasks[] = {&a, &b, &c};

        for (FakeTask *task : tasks)
        {
            task->status_ = task::WaitStatus::NONE;
            task->blocks_ = 0;
            task->on_block_ = nullptr;
            task->on_prepare_ = nullptr;
        }

        memset(page, 0, sizeof(page));

        received = 0;
        receive_while_serving = 0;
        replied = 0;
        c_called = 0;
        data_received = 0;

        channel = &under_test;
        channel->SetMemory(page, DATA_SIZE);

        FakeWaitPolicy::current_ = &a;
    }

    //  Hooks run while A is blocked.

    void DriverEchoes(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->Receive(TIMEOUT);
        receive_while_serving = channel->Receive(TIMEOUT);
        replied = channel->Reply(Answer(static_cast<size_t>(received)));
    }

    void DriverTakesTheRequest(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->Receive(TIMEOUT);
    }

    //  Its reply doesn't fit, which it ignores.

    size_t long_reply_length;
    size_t long_data_length;

    void DriverRepliesTooLong(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->Receive(TIMEOUT);
        memset(page + CHANNEL_REPLY_OFFSET, 0x33, 16);
        memset(page + CHANNEL_DATA_OFFSET, 0x33, 16);
        replied = channel->Reply(long_reply_length, long_data_length);
        CHECK_EQUAL(CHANNEL_NOT_SERVING, channel->Reply(0));
    }

    //  The driver's answer to data: each byte of it complemented, the same length, and a reply of 1 byte.

    void DriverComplementsTheData(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->Receive(TIMEOUT, data_received);

        for (size_t i = 0; i < data_received; i++)
        {
            page[CHANNEL_DATA_OFFSET + i] = static_cast<uint8_t>(~page[CHANNEL_DATA_OFFSET + i]);
        }

        page[CHANNEL_REPLY_OFFSET] = 0x5A;
        replied = channel->Reply(1, data_received);
    }

    void DriverExitsHoldingTheRequest(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->Receive(TIMEOUT);
        channel->Unbind(DRIVER);
    }

    void DriverExitsBeforeReceiving(FakeTask &)
    {
        channel->Unbind(DRIVER);
    }

    void DriverRepliesAsTheTimeoutPasses(FakeTask &)
    {
        DriverEchoes(a);
        FakeWaitPolicy::now_ticks_ += 10 * TIMEOUT.count();
    }

    //  While A waits its turn: the driver answers the request A's earlier call abandoned, and A is next.

    void DriverAnswersTheAbandonedRequest(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        CHECK_EQUAL(CHANNEL_ABANDONED, channel->Reply(0));

        a.on_block_ = DriverEchoes;
    }

    //  While A's request is in service, C calls and gives up waiting its turn; then the driver answers A.

    void SecondCallerTimesOutThenDriverEchoes(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->Receive(TIMEOUT);

        FakeWaitPolicy::current_ = &c;

        uint8_t request[4] = {9, 9, 9, 9};
        uint8_t reply[4] = {};
        size_t reply_length = 0;

        c_called = channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT);

        FakeWaitPolicy::current_ = &b;

        replied = channel->Reply(Answer(static_cast<size_t>(received)));
    }

    //  Runs while the driver, B, waits for a request: A calls, and gives up before the driver runs.

    void CallerGivesUpBeforeTheDriverRuns(FakeTask &)
    {
        FakeWaitPolicy::current_ = &a;

        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        c_called = channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT);
    }

    //  A call of 'length' bytes, 0, 1, 2 ..., checked against DriverEchoes's answer.

    int EchoCall(size_t length)
    {
        uint8_t request[CHANNEL_MESSAGE_MAX];
        uint8_t reply[CHANNEL_MESSAGE_MAX];
        size_t reply_length = 0;

        for (size_t i = 0; i < length; i++)
        {
            request[i] = static_cast<uint8_t>(i);
            reply[i] = 0;
        }

        FakeWaitPolicy::current_ = &a;
        a.on_block_ = DriverEchoes;

        const int result = channel->Call(request, length, reply, sizeof(reply), reply_length, TIMEOUT);

        if (result == CHANNEL_SUCCESS)
        {
            CHECK_EQUAL(length, reply_length);

            for (size_t i = 0; i < length; i++)
            {
                CHECK_EQUAL(static_cast<uint8_t>(i + 1), reply[i]);
            }
        }

        return result;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelTests, OneDriverServesAChannel)
    {
        Channel unpaged;

        CHECK_FALSE(unpaged.Bind(DRIVER));

        Channel under_test;
        Reset(under_test);

        CHECK_EQUAL(0U, channel->Server());
        CHECK_FALSE(channel->Bind(0));
        CHECK_TRUE(channel->Bind(DRIVER));
        CHECK_TRUE(channel->Bind(DRIVER));
        CHECK_FALSE(channel->Bind(OTHER_DRIVER));

        channel->Unbind(OTHER_DRIVER);
        CHECK_EQUAL(DRIVER, channel->Server());

        channel->Unbind(DRIVER);
        CHECK_EQUAL(0U, channel->Server());
        CHECK_TRUE(channel->Bind(OTHER_DRIVER));
    }

    TEST(ChannelTests, CallsFailAtOnceWithNoDriver)
    {
        Channel under_test;
        Reset(under_test);

        uint8_t request[1] = {1};
        uint8_t reply[1] = {};
        size_t reply_length = 99;

        CHECK_EQUAL(CHANNEL_NO_SERVER, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(0U, reply_length);
        CHECK_EQUAL(0U, a.blocks_);
    }

    TEST(ChannelTests, RequestReachesTheDriverAndTheReplyComesBack)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));
        CHECK_EQUAL(3, received);
        CHECK_EQUAL(CHANNEL_REPLY_PENDING, receive_while_serving);
        CHECK_EQUAL(CHANNEL_SUCCESS, replied);

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_NOT_SERVING, channel->Reply(0));
    }

    TEST(ChannelTests, MessagesOfEveryLengthUpToTheMaximumPass)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        const size_t lengths[] = {0, 1, 255, 256, CHANNEL_MESSAGE_MAX - 1, CHANNEL_MESSAGE_MAX};

        for (size_t length : lengths)
        {
            CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(length));
            CHECK_EQUAL(static_cast<int>(length), received);
        }
    }

    TEST(ChannelTests, OverlongRequestsNeverReachTheDriver)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        static uint8_t request[CHANNEL_MESSAGE_MAX + 1];
        uint8_t reply[1] = {};
        size_t reply_length = 0;

        CHECK_EQUAL(CHANNEL_TOO_LONG, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Receive(TIMEOUT));
    }

    TEST(ChannelTests, AReplyThatDoesNotFitEndsTheCallAndTheNextOneWorks)
    {
        struct Lengths
        {
            size_t reply_;
            size_t data_;
        };

        constexpr Lengths TOO_LONG[] = {{5, 0}, {4, 17}, {5, 17}, {CHANNEL_MESSAGE_MAX + 1, 0}, {0, DATA_SIZE + 1}};

        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        for (const Lengths &lengths : TOO_LONG)
        {
            uint8_t request[1] = {10};
            uint8_t reply[8] = {};
            uint8_t data[32] = {};

            task::ChannelCall call;

            call.request = request;
            call.request_length = sizeof(request);
            call.reply = reply;
            call.reply_capacity = 4;
            call.data_in = data;
            call.data_in_capacity = 16;

            long_reply_length = lengths.reply_;
            long_data_length = lengths.data_;
            FakeWaitPolicy::current_ = &a;
            a.on_block_ = DriverRepliesTooLong;

            CHECK_EQUAL(CHANNEL_TOO_LONG, channel->Call(call, TIMEOUT));
            CHECK_EQUAL(CHANNEL_TOO_LONG, replied);
            CHECK_EQUAL(0U, call.reply_length);
            CHECK_EQUAL(0U, call.data_in_length);
            CHECK_EQUAL(0, reply[0]);
            CHECK_EQUAL(0, data[0]);

            CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));
            CHECK_EQUAL(CHANNEL_SUCCESS, replied);
        }
    }

    TEST(ChannelTests, TimeoutBeforeTheDriverReceivesWithdrawsTheRequest)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Receive(TIMEOUT));

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(2));
    }

    TEST(ChannelTests, ARequestWakesTheWaitingDriver)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        FakeWaitPolicy::current_ = &b;
        b.on_block_ = CallerGivesUpBeforeTheDriverRuns;

        //  The caller withdrew its request before the driver ran, so the driver's wait goes on, and times out.

        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Receive(TIMEOUT));
        CHECK_EQUAL(CHANNEL_TIMED_OUT, c_called);
        STRCMP_EQUAL("B", FakeWaitPolicy::wake_log_);
    }

    TEST(ChannelTests, AKillEndsTheDriversReceiveAndLeavesTheChannelServed)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        FakeWaitPolicy::current_ = &b;
        b.on_block_ = [](FakeTask &blocked) { FakeWaitPolicy::Wake(blocked, task::WaitStatus::INTERRUPTED); };

        CHECK_EQUAL(CHANNEL_INTERRUPTED, channel->Receive(TIMEOUT));
        CHECK_EQUAL(DRIVER, channel->Server());

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(2));
    }

    TEST(ChannelTests, ASignalEndsTheDriversReceiveWithAnEvent)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        FakeWaitPolicy::current_ = &b;
        b.on_block_ = [](FakeTask &) { channel->Signal(); };

        CHECK_EQUAL(CHANNEL_EVENT, channel->Receive(TIMEOUT));
        CHECK_EQUAL(1U, b.blocks_);
        STRCMP_EQUAL("B", FakeWaitPolicy::wake_log_);
    }

    TEST(ChannelTests, SignalsMergeUntilAReceiveTakesThem)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        channel->Signal();
        channel->Signal();

        FakeWaitPolicy::current_ = &b;

        CHECK_EQUAL(CHANNEL_EVENT, channel->Receive(TIMEOUT));
        CHECK_EQUAL(0U, b.blocks_);
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Receive(TIMEOUT));
    }

    void DriverReceivesWithAnEventPending(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        channel->Signal();
        received = channel->Receive(TIMEOUT);
        replied = channel->Reply(Answer(static_cast<size_t>(received)));
    }

    TEST(ChannelTests, ARequestComesBeforeAPendingEvent)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        a.on_block_ = DriverReceivesWithAnEventPending;

        CHECK_EQUAL(CHANNEL_SUCCESS, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(2, received);
        CHECK_EQUAL(CHANNEL_SUCCESS, replied);

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_EVENT, channel->Receive(TIMEOUT));
    }

    TEST(ChannelTests, AnEventDoesNotOutliveItsDriver)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        channel->Signal();
        channel->Unbind(DRIVER);

        CHECK_TRUE(channel->Bind(OTHER_DRIVER));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Receive(TIMEOUT));
    }

    TEST(ChannelTests, LateReplyAfterATimeoutIsDroppedAndTheChannelRecovers)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {5, 6};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        a.on_block_ = DriverTakesTheRequest;

        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(2, received);
        CHECK_EQUAL(0U, reply_length);

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_REPLY_PENDING, channel->Receive(TIMEOUT));
        CHECK_EQUAL(CHANNEL_ABANDONED, channel->Reply(Answer(2)));
        CHECK_EQUAL(0, reply[0]);

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(7));
    }

    TEST(ChannelTests, AnAbandonedRequestHoldsTheChannelUntilTheDriverAnswers)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {5, 6};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        a.on_block_ = DriverTakesTheRequest;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));

        //  The next call waits its turn, the driver answers the abandoned request, then this one.

        FakeWaitPolicy::current_ = &a;
        a.blocks_ = 0;
        a.on_block_ = DriverAnswersTheAbandonedRequest;

        CHECK_EQUAL(CHANNEL_SUCCESS, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(2U, reply_length);
        CHECK_EQUAL(6, reply[0]);
        CHECK_EQUAL(7, reply[1]);
        CHECK_EQUAL(2U, a.blocks_);
    }

    TEST(ChannelTests, AReplyThatRacesTheTimeoutStillCounts)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[3] = {1, 2, 3};
        uint8_t reply[3] = {};
        size_t reply_length = 0;

        a.on_block_ = DriverRepliesAsTheTimeoutPasses;

        CHECK_EQUAL(CHANNEL_SUCCESS, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(3U, reply_length);
        CHECK_EQUAL(4, reply[2]);
    }

    TEST(ChannelTests, CallersTakeTurnsEachWithinItsOwnTimeout)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        a.on_block_ = SecondCallerTimesOutThenDriverEchoes;

        CHECK_EQUAL(CHANNEL_SUCCESS, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(CHANNEL_TIMED_OUT, c_called);
        CHECK_EQUAL(1U, c.blocks_);
        CHECK_EQUAL(2, reply[0]);
        CHECK_EQUAL(3, reply[1]);

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(1));
    }

    //  C waits its turn while A, which never waits, calls again and again: each hook has the driver finish a request, and A at
    //      once make another.  before_c_resumes then runs, with the channel handed to C.

    void (*before_c_resumes)() = nullptr;
    int barged = 0;

    void BargeIn()
    {
        const uint8_t request[1] = {1};
        uint8_t reply[1] = {};
        size_t reply_length = 0;

        FakeWaitPolicy::current_ = &b;
        channel->Reply(0);

        received = 0;
        FakeWaitPolicy::current_ = &a;
        a.on_block_ = DriverTakesTheRequest;
        barged = channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT);
        a.on_block_ = nullptr;
    }

    void BargeInOnceMore(FakeTask &)
    {
        BargeIn();

        c.on_block_ = DriverEchoes;

        if (before_c_resumes != nullptr)
        {
            before_c_resumes();
        }
    }

    void BargeInAhead(FakeTask &)
    {
        BargeIn();
        CHECK_EQUAL(1, received);

        c.on_block_ = BargeInOnceMore;
    }

    //  C's call, of one byte.

    int CallThroughBarging(void (*before_resuming)())
    {
        const uint8_t request[1] = {41};
        uint8_t reply[1] = {};
        size_t reply_length = 0;

        before_c_resumes = before_resuming;

        FakeWaitPolicy::current_ = &a;
        a.on_block_ = DriverTakesTheRequest;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));

        FakeWaitPolicy::current_ = &c;
        c.on_block_ = BargeInAhead;

        const int result = channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT);

        CHECK_EQUAL((result == CHANNEL_SUCCESS) ? 42 : 0, reply[0]);

        return result;
    }

    TEST(ChannelTests, ACallerThatLostItsTurnOnceIsNextWhoeverElseCalls)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        CHECK_EQUAL(CHANNEL_SUCCESS, CallThroughBarging(nullptr));
        CHECK_EQUAL(CHANNEL_TIMED_OUT, barged);

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));
    }

    TEST(ChannelTests, ATurnHandedToACallerPassesOnWhenItCantBeUsed)
    {
        Channel under_test;
        Reset(under_test);

        //  The driver exits before the caller runs.

        CHECK_TRUE(channel->Bind(DRIVER));
        CHECK_EQUAL(CHANNEL_NO_SERVER, CallThroughBarging([]() { channel->Unbind(DRIVER); }));
        CHECK_TRUE(channel->Bind(OTHER_DRIVER));
        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));

        //  Admission closes: the driver finds the channel idle, and the caller waits until it opens.

        CHECK_EQUAL(CHANNEL_SUCCESS, CallThroughBarging([]()
                                                        {
                                                            channel->CloseAdmission(FakeWaitPolicy::now_ticks_ + 1000);

                                                            c.on_block_ = [](FakeTask &)
                                                            {
                                                                FakeWaitPolicy::current_ = &b;
                                                                CHECK_EQUAL(CHANNEL_SUCCESS, channel->AwaitIdle());
                                                                channel->OpenAdmission();
                                                                c.on_block_ = DriverEchoes;
                                                            };
                                                        }));
        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));
    }

    TEST(ChannelTests, ACallerThatGivesUpAfterLosingItsTurnLeavesTheChannelFree)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        const uint8_t request[1] = {1};
        uint8_t reply[1] = {};
        size_t reply_length = 0;

        a.on_block_ = DriverTakesTheRequest;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));

        FakeWaitPolicy::current_ = &c;
        c.on_block_ = [](FakeTask &) { BargeIn(); };
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_ABANDONED, channel->Reply(0));
        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));
    }

    TEST(ChannelTests, DriverExitFailsTheCallItHeld)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        a.on_block_ = DriverExitsHoldingTheRequest;

        CHECK_EQUAL(CHANNEL_SERVER_EXITED, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(2, received);
        CHECK_EQUAL(0U, reply_length);

        CHECK_EQUAL(CHANNEL_NO_SERVER, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
    }

    TEST(ChannelTests, DriverExitBeforeReceivingFailsTheCall)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        a.on_block_ = DriverExitsBeforeReceiving;

        CHECK_EQUAL(CHANNEL_SERVER_EXITED, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
    }

    TEST(ChannelTests, ARestartedDriverServesTheNextCall)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        //  Exiting with an abandoned request frees the channel; exiting with one in flight fails it.

        a.on_block_ = DriverTakesTheRequest;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));

        channel->Unbind(DRIVER);
        CHECK_TRUE(channel->Bind(OTHER_DRIVER));

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(2));

        FakeWaitPolicy::current_ = &a;
        a.on_block_ = DriverExitsHoldingTheRequest;
        channel->Unbind(OTHER_DRIVER);
        CHECK_TRUE(channel->Bind(DRIVER));

        CHECK_EQUAL(CHANNEL_SERVER_EXITED, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_TRUE(channel->Bind(OTHER_DRIVER));

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(1));
    }

    TEST(ChannelTests, DataTravelsBothWaysBesideTheMessages)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        CHECK_EQUAL(DATA_SIZE, channel->DataSize());

        static uint8_t out[DATA_SIZE];
        static uint8_t in[DATA_SIZE];
        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};

        for (size_t i = 0; i < DATA_SIZE; i++)
        {
            out[i] = static_cast<uint8_t>(i * 7);
            in[i] = 0;
        }

        const size_t lengths[] = {1, 512, DATA_SIZE};

        for (size_t length : lengths)
        {
            task::ChannelCall call;

            call.request = request;
            call.request_length = sizeof(request);
            call.reply = reply;
            call.reply_capacity = sizeof(reply);
            call.data_out = out;
            call.data_out_length = length;
            call.data_in = in;
            call.data_in_capacity = sizeof(in);

            FakeWaitPolicy::current_ = &a;
            a.on_block_ = DriverComplementsTheData;

            CHECK_EQUAL(CHANNEL_SUCCESS, channel->Call(call, TIMEOUT));
            CHECK_EQUAL(2, received);
            CHECK_EQUAL(length, data_received);
            CHECK_EQUAL(1U, call.reply_length);
            CHECK_EQUAL(0x5A, reply[0]);
            CHECK_EQUAL(length, call.data_in_length);
            CHECK_EQUAL(static_cast<uint8_t>(~out[0]), in[0]);
            CHECK_EQUAL(static_cast<uint8_t>(~out[length - 1]), in[length - 1]);
        }

        //  A call with messages only tells the driver it carries no data.

        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));

        FakeWaitPolicy::current_ = &a;
        a.on_block_ = DriverComplementsTheData;

        size_t reply_length = 0;

        CHECK_EQUAL(CHANNEL_SUCCESS, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(0U, data_received);
    }

    TEST(ChannelTests, DataBeyondTheAreaIsRefused)
    {
        Channel under_test;
        Reset(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        static uint8_t out[DATA_SIZE + 1];
        uint8_t request[1] = {1};

        task::ChannelCall call;

        call.request = request;
        call.request_length = sizeof(request);
        call.data_out = out;
        call.data_out_length = sizeof(out);

        CHECK_EQUAL(CHANNEL_TOO_LONG, channel->Call(call, TIMEOUT));
        CHECK_EQUAL(0U, a.blocks_);
    }

    TEST(ChannelTests, AChannelWithNoDataAreaCarriesMessagesOnly)
    {
        Channel under_test;
        Reset(under_test);

        channel->SetMemory(page, 0);
        CHECK_TRUE(channel->Bind(DRIVER));

        uint8_t out[1] = {1};
        uint8_t request[1] = {1};

        task::ChannelCall call;

        call.request = request;
        call.request_length = sizeof(request);
        call.data_out = out;
        call.data_out_length = sizeof(out);

        CHECK_EQUAL(CHANNEL_TOO_LONG, channel->Call(call, TIMEOUT));
        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(1));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_NOT_SERVING, channel->Reply(0, 1));
    }

    //  A process's memory: copies fail while its bad_ flag is set.

    struct ClientMemory
    {
        static inline bool bad_source_ = false;
        static inline bool bad_destination_ = false;

        static bool CopyFromCaller(void *to, const void *from, size_t length)
        {
            if (!bad_source_)
            {
                memcpy(to, from, length);
            }

            return !bad_source_;
        }

        static bool CopyToCaller(void *to, const void *from, size_t length)
        {
            if (!bad_destination_)
            {
                memcpy(to, from, length);
            }

            return !bad_destination_;
        }
    };

    constexpr uint32_t CLIENT = 21;
    constexpr uint32_t OTHER_CLIENT = 22;

    using Connection = minstd::unique_ptr<task::ChannelConnection>;

    Connection Connect(uint32_t process_id)
    {
        return make_dynamic_unique<task::ChannelConnection>(process_id);
    }

    task::ChannelReceipt receipt;

    void DriverEchoesAClient(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->ReceiveFrom(0, receipt);
        replied = channel->Reply(Answer(static_cast<size_t>(received)));
    }

    void Kill(FakeTask &blocked)
    {
        FakeWaitPolicy::Wake(blocked, task::WaitStatus::INTERRUPTED);
    }

    void DriverTakesTheRequestThenTheClientIsKilled(FakeTask &blocked)
    {
        DriverTakesTheRequest(blocked);
        Kill(blocked);
    }

    void ResetForClients(Channel &under_test)
    {
        Reset(under_test);
        ClientMemory::bad_source_ = false;
        ClientMemory::bad_destination_ = false;
        receipt = task::ChannelReceipt{};
        CHECK_TRUE(channel->Bind(DRIVER));
    }

    //  A 2-byte call by the client, from task A with no deadline.

    int ClientCall(const Connection &client, void (*on_block)(FakeTask &))
    {
        const uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        task::ChannelCall call = {.request = request, .request_length = sizeof(request), .reply = reply, .reply_capacity = sizeof(reply)};

        FakeWaitPolicy::current_ = &a;
        a.status_ = task::WaitStatus::NONE;
        a.on_block_ = on_block;

        const int result = channel->CallAs<ClientMemory>(*client, call, 0);

        if (result == CHANNEL_SUCCESS)
        {
            CHECK_EQUAL(2U, call.reply_length);
            CHECK_EQUAL(3, reply[1]);
        }

        return result;
    }

    int ReceiveAsDriver()
    {
        FakeWaitPolicy::current_ = &b;

        return channel->ReceiveFrom(FakeWaitPolicy::DeadlineAfter(TIMEOUT), receipt);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelClientTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelClientTests, TheDriverLearnsWhoSentEachRequest)
    {
        Channel under_test;
        ResetForClients(under_test);

        const Connection client = Connect(CLIENT);
        const Connection other = Connect(OTHER_CLIENT);

        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(other, DriverEchoesAClient));
        CHECK_EQUAL(OTHER_CLIENT, receipt.client_);
        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));
        CHECK_EQUAL(CLIENT, receipt.client_);

        uint8_t request[1] = {1};
        uint8_t reply[1] = {};
        size_t reply_length = 0;

        FakeWaitPolicy::current_ = &a;
        a.on_block_ = DriverEchoesAClient;
        CHECK_EQUAL(CHANNEL_SUCCESS, channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT));
        CHECK_EQUAL(static_cast<uint32_t>(CHANNEL_KERNEL_CLIENT), receipt.client_);
    }

    TEST(ChannelClientTests, ABadAddressFailsTheCallAndFreesTheChannel)
    {
        Channel under_test;
        ResetForClients(under_test);

        const Connection client = Connect(CLIENT);

        ClientMemory::bad_source_ = true;
        a.blocks_ = 0;
        CHECK_EQUAL(CHANNEL_BAD_ADDRESS, ClientCall(client, nullptr));
        CHECK_EQUAL(0U, a.blocks_);
        CHECK_EQUAL(CHANNEL_TIMED_OUT, ReceiveAsDriver());
        ClientMemory::bad_source_ = false;

        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));

        ClientMemory::bad_destination_ = true;
        CHECK_EQUAL(CHANNEL_BAD_ADDRESS, ClientCall(client, DriverEchoesAClient));
        ClientMemory::bad_destination_ = false;

        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));
    }

    TEST(ChannelClientTests, AKillEndsAClientsCall)
    {
        Channel under_test;
        ResetForClients(under_test);

        const Connection client = Connect(CLIENT);

        //  Before the driver takes the request, it is withdrawn.

        CHECK_EQUAL(CHANNEL_INTERRUPTED, ClientCall(client, Kill));
        CHECK_EQUAL(CHANNEL_TIMED_OUT, ReceiveAsDriver());

        //  After, the driver still holds it, so another call killed while waiting its turn leaves it alone.

        CHECK_EQUAL(CHANNEL_INTERRUPTED, ClientCall(client, DriverTakesTheRequestThenTheClientIsKilled));
        CHECK_EQUAL(CHANNEL_INTERRUPTED, ClientCall(client, Kill));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_ABANDONED, channel->Reply(0));

        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));
    }

    TEST(ChannelClientTests, TheDriverIsToldOnceOfEachClientsExit)
    {
        Channel under_test;
        ResetForClients(under_test);

        channel->Disconnect(Connection());
        CHECK_EQUAL(CHANNEL_TIMED_OUT, ReceiveAsDriver());

        channel->Disconnect(Connect(CLIENT));
        CHECK_EQUAL(CHANNEL_CLIENT_EXITED, ReceiveAsDriver());
        CHECK_EQUAL(CLIENT, receipt.client_);
        CHECK_EQUAL(CHANNEL_TIMED_OUT, ReceiveAsDriver());

        //  One that comes while the driver waits wakes it.

        FakeWaitPolicy::current_ = &b;
        b.on_block_ = [](FakeTask &) { channel->Disconnect(Connect(OTHER_CLIENT)); };
        CHECK_EQUAL(CHANNEL_CLIENT_EXITED, ReceiveAsDriver());
        CHECK_EQUAL(OTHER_CLIENT, receipt.client_);
    }

    TEST(ChannelClientTests, EveryOneOfManyExitsIsReportedAndFreed)
    {
        constexpr uint32_t CLIENTS = 5000;
        static bool reported[CLIENTS];

        Channel under_test;
        ResetForClients(under_test);
        memset(reported, 0, sizeof(reported));

        const size_t blocks = __os_dynamic_heap_core.blocks_in_use();

        for (uint32_t i = 0; i < CLIENTS; i++)
        {
            channel->Disconnect(Connect(1 + i));
        }

        CHECK_EQUAL(blocks + CLIENTS, __os_dynamic_heap_core.blocks_in_use());

        for (uint32_t i = 0; i < CLIENTS; i++)
        {
            CHECK_EQUAL(CHANNEL_CLIENT_EXITED, ReceiveAsDriver());
            CHECK_TRUE((receipt.client_ >= 1) && (receipt.client_ <= CLIENTS));
            CHECK_FALSE(reported[receipt.client_ - 1]);
            reported[receipt.client_ - 1] = true;
        }

        CHECK_EQUAL(CHANNEL_TIMED_OUT, ReceiveAsDriver());
        CHECK_EQUAL(blocks, __os_dynamic_heap_core.blocks_in_use());
    }

    TEST(ChannelClientTests, AnExitComesBeforeAWaitingRequestWhichIsKept)
    {
        Channel under_test;
        ResetForClients(under_test);

        const Connection client = Connect(CLIENT);

        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, [](FakeTask &blocked)
                                                {
                                                    channel->Disconnect(Connect(OTHER_CLIENT));
                                                    CHECK_EQUAL(CHANNEL_CLIENT_EXITED, ReceiveAsDriver());
                                                    CHECK_EQUAL(OTHER_CLIENT, receipt.client_);
                                                    DriverEchoesAClient(blocked);
                                                }));
        CHECK_EQUAL(CLIENT, receipt.client_);
    }

    TEST(ChannelClientTests, APlainReceiveNeverReturnsAnExit)
    {
        Channel under_test;
        ResetForClients(under_test);

        const size_t blocks = __os_dynamic_heap_core.blocks_in_use();

        channel->Disconnect(Connect(CLIENT));
        channel->Disconnect(Connect(OTHER_CLIENT));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, channel->Receive(TIMEOUT));
        CHECK_EQUAL(CHANNEL_TIMED_OUT, ReceiveAsDriver());
        CHECK_EQUAL(blocks, __os_dynamic_heap_core.blocks_in_use());
    }

    TEST(ChannelClientTests, ConnectionsOutliveTheDriverButItsUndeliveredExitsDoNot)
    {
        Channel under_test;
        ResetForClients(under_test);

        const Connection client = Connect(CLIENT);
        const size_t blocks = __os_dynamic_heap_core.blocks_in_use();

        channel->Disconnect(Connect(OTHER_CLIENT));
        channel->Unbind(DRIVER);
        CHECK_EQUAL(blocks, __os_dynamic_heap_core.blocks_in_use());

        CHECK_EQUAL(CHANNEL_NO_SERVER, ClientCall(client, nullptr));

        //  With no driver there is nobody to tell.

        channel->Disconnect(Connect(OTHER_CLIENT));
        CHECK_EQUAL(blocks, __os_dynamic_heap_core.blocks_in_use());

        CHECK_TRUE(channel->Bind(OTHER_DRIVER));
        CHECK_EQUAL(CHANNEL_TIMED_OUT, ReceiveAsDriver());
        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));
    }

    //  Swapping the driver: B is the old one, D the new.

    FakeTask d('D');

    constexpr uint64_t PARKED_FOR = 50 * TIMEOUT.count();

    int quiesced = 0;
    int idle = 0;

    int PlainCall(FakeTask &caller)
    {
        uint8_t request[2] = {1, 2};
        uint8_t reply[2] = {};
        size_t reply_length = 0;

        FakeWaitPolicy::current_ = &caller;

        return channel->Call(request, sizeof(request), reply, sizeof(reply), reply_length, TIMEOUT);
    }

    void ResetSwap(Channel &under_test)
    {
        Reset(under_test);

        d.status_ = task::WaitStatus::NONE;
        d.blocks_ = 0;
        d.on_block_ = nullptr;
        d.on_prepare_ = nullptr;
        quiesced = 0;
        idle = 0;
    }

    void CloseAdmission()
    {
        channel->CloseAdmission(FakeWaitPolicy::now_ticks_ + PARKED_FOR);
    }

    //  While A is parked, for longer than its own timeout: D takes the channel over and lets A in.

    void NewDriverTakesOver(FakeTask &)
    {
        FakeWaitPolicy::now_ticks_ += 5 * TIMEOUT.count();

        CHECK_TRUE(channel->Rebind(DRIVER, OTHER_DRIVER));

        a.on_block_ = DriverEchoes;

        CHECK_TRUE(channel->BeginServing());
        CHECK_FALSE(channel->BeginServing());
    }

    void AdmissionOpensAndTheTimeoutPasses(FakeTask &)
    {
        FakeWaitPolicy::now_ticks_ += 5 * TIMEOUT.count();
        channel->OpenAdmission();
        FakeWaitPolicy::now_ticks_ += TIMEOUT.count();
    }

    //  While A has its request in the channel: admission closes, C is parked, and the driver finishes A's request.

    void AdmissionClosesThenTheDriverEchoes(FakeTask &)
    {
        CloseAdmission();

        c.on_block_ = [](FakeTask &)
        {
            FakeWaitPolicy::current_ = &b;

            received = channel->Receive(TIMEOUT);
            idle = channel->AwaitIdle();
            replied = channel->Reply(Answer(static_cast<size_t>(received)));
            quiesced = channel->Receive(TIMEOUT);

            FakeWaitPolicy::now_ticks_ += PARKED_FOR + TIMEOUT.count();
        };

        c_called = PlainCall(c);
    }

    void AdmissionCloses(FakeTask &)
    {
        CloseAdmission();
    }

    void AdmissionOpens(FakeTask &)
    {
        channel->OpenAdmission();
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelSwapTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelSwapTests, ACallerParkedLongerThanItsTimeoutIsServedByTheNewDriver)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        CloseAdmission();

        a.on_block_ = NewDriverTakesOver;

        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));
        CHECK_EQUAL(2, received);
        CHECK_EQUAL(OTHER_DRIVER, channel->Server());
        CHECK_FALSE(channel->AdmissionClosed());
    }

    TEST(ChannelSwapTests, ACallersOwnTimeoutRunsAgainOnceAdmissionOpens)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        //  Another request in the channel, so A can't be let in when admission opens.

        c.on_block_ = DriverTakesTheRequest;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, PlainCall(c));

        CloseAdmission();
        a.on_block_ = AdmissionOpensAndTheTimeoutPasses;

        const uint64_t called_at = FakeWaitPolicy::now_ticks_;

        CHECK_EQUAL(CHANNEL_TIMED_OUT, PlainCall(a));
        CHECK_EQUAL(called_at + (6 * TIMEOUT.count()), FakeWaitPolicy::now_ticks_);
        CHECK_EQUAL(1U, a.blocks_);
    }

    TEST(ChannelSwapTests, ParkingEndsAtItsLimit)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        CloseAdmission();

        CHECK_EQUAL(CHANNEL_TIMED_OUT, PlainCall(a));
        CHECK_EQUAL(FakeWaitPolicy::now_ticks_ + PARKED_FOR + TIMEOUT.count(), a.deadline_);

        //  No driver: refused for that, but only at the same point.

        channel->Unbind(DRIVER);

        CHECK_EQUAL(CHANNEL_NO_SERVER, PlainCall(a));
        CHECK_EQUAL(FakeWaitPolicy::now_ticks_ + PARKED_FOR + TIMEOUT.count(), a.deadline_);

        //  Past the limit, a new caller gets its own timeout and no more.

        FakeWaitPolicy::now_ticks_ += 2 * PARKED_FOR;

        CHECK_EQUAL(CHANNEL_NO_SERVER, PlainCall(a));
        CHECK_EQUAL(FakeWaitPolicy::now_ticks_ + TIMEOUT.count(), a.deadline_);
    }

    TEST(ChannelSwapTests, TheDriverFinishesItsRequestThenIsToldToQuiesce)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        a.on_block_ = AdmissionClosesThenTheDriverEchoes;

        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));
        CHECK_EQUAL(2, received);
        CHECK_EQUAL(CHANNEL_REPLY_PENDING, idle);
        CHECK_EQUAL(CHANNEL_SUCCESS, replied);
        CHECK_EQUAL(CHANNEL_QUIESCE, quiesced);
        CHECK_EQUAL(CHANNEL_TIMED_OUT, c_called);

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_SUCCESS, channel->AwaitIdle());
    }

    TEST(ChannelSwapTests, ClosingAdmissionEndsTheDriversReceive)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        FakeWaitPolicy::current_ = &b;
        b.on_block_ = AdmissionCloses;

        CHECK_EQUAL(CHANNEL_QUIESCE, channel->Receive(TIMEOUT));
        CHECK_FALSE(channel->BeginServing());
        CHECK_TRUE(channel->AdmissionClosed());
    }

    TEST(ChannelSwapTests, TheDriverServesOnWhenTheSwapIsCalledOff)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));

        a.on_block_ = DriverTakesTheRequest;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, PlainCall(a));

        CloseAdmission();
        channel->OpenAdmission();

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_NOT_SERVING, channel->AwaitIdle());
        CHECK_EQUAL(CHANNEL_ABANDONED, channel->Reply(0));
        CHECK_EQUAL(CHANNEL_SUCCESS, EchoCall(3));

        //  A caller parked when it is called off goes to the same driver.

        CloseAdmission();
        a.on_block_ = [](FakeTask &blocked)
        {
            AdmissionOpens(blocked);
            a.on_block_ = DriverEchoes;
        };

        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));
    }

    TEST(ChannelSwapTests, RebindNeedsAClosedIdleChannelAndItsServer)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        CHECK_FALSE(channel->Rebind(DRIVER, OTHER_DRIVER));

        a.on_block_ = DriverTakesTheRequest;
        CHECK_EQUAL(CHANNEL_TIMED_OUT, PlainCall(a));

        CloseAdmission();
        CHECK_FALSE(channel->Rebind(DRIVER, OTHER_DRIVER));

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_ABANDONED, channel->Reply(0));

        CHECK_FALSE(channel->Rebind(OTHER_DRIVER, DRIVER));
        CHECK_FALSE(channel->Rebind(DRIVER, 0));
        CHECK_FALSE(channel->Rebind(0, OTHER_DRIVER));
        CHECK_TRUE(channel->Rebind(DRIVER, OTHER_DRIVER));

        //  The old driver's exit no longer concerns the channel.

        channel->Unbind(DRIVER);
        CHECK_EQUAL(OTHER_DRIVER, channel->Server());
    }

    //  What a client's record limits it by reaches its server, or no request does.

    Connection ConnectWith(uint32_t process_id, const RecordBuilder &record)
    {
        return make_dynamic_unique<task::ChannelConnection>(process_id, ChannelScopes(record.Entries(), "echo"));
    }

    struct GivenScopes
    {
        int result_;
        size_t length_ = 0;
        uint8_t bytes_[256] = {};
    };

    GivenScopes given;
    uint32_t asked_for;

    //  Process ids aren't used again, so a channel may remember what it found out about one.

    uint32_t NextServer()
    {
        static uint32_t next = 1000;

        return next++;
    }

    void DriverAsksForScopesThenReplies(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;

        received = channel->ReceiveFrom(0, receipt);
        given = {};
        given.result_ = channel->ScopesOf(asked_for, minstd::byte_region(given.bytes_, sizeof(given.bytes_)), given.length_);
        replied = channel->Reply(Answer(static_cast<size_t>(received)));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelScopesOfTests)
    {
        RecordBuilder record_;

        void setup() override
        {
            record_.Entry(PROGRAM_ENTRY_CHANNEL, "echo");
            record_.Attribute("limit", uint64_t{3});
        }
    };
#pragma GCC diagnostic pop

    TEST(ChannelScopesOfTests, TheServerIsGivenItsClientsLinesAndNoOthers)
    {
        Channel under_test;
        ResetForClients(under_test);
        channel->Unbind(DRIVER);
        CHECK_TRUE(channel->Bind(DRIVER, "limit"));

        Connection client = ConnectWith(CLIENT, record_);

        channel->Connect(*client);
        asked_for = CLIENT;
        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverAsksForScopesThenReplies));
        CHECK_EQUAL(CHANNEL_SUCCESS, given.result_);
        CHECK_TRUE(minstd::equal_bytes(record_.Entries(), minstd::byte_view(given.bytes_, given.length_)));

        for (const uint32_t other : {OTHER_CLIENT, uint32_t{CHANNEL_KERNEL_CLIENT}})
        {
            asked_for = other;
            CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverAsksForScopesThenReplies));
            CHECK_EQUAL(CHANNEL_NO_CLIENT, given.result_);
            CHECK_EQUAL(0U, given.length_);
        }
    }

    TEST(ChannelScopesOfTests, OnlyTheKernelsOwnRequestIsFromTheKernel)
    {
        Channel under_test;
        ResetForClients(under_test);

        asked_for = CHANNEL_KERNEL_CLIENT;
        a.on_block_ = DriverAsksForScopesThenReplies;
        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));
        CHECK_EQUAL(CHANNEL_FROM_KERNEL, given.result_);

        //  Once it is answered, there is no such request.

        size_t length = 1;

        CHECK_EQUAL(CHANNEL_NO_CLIENT, channel->ScopesOf(CHANNEL_KERNEL_CLIENT, minstd::byte_region(given.bytes_, sizeof(given.bytes_)), length));
        CHECK_EQUAL(0U, length);
    }

    TEST(ChannelScopesOfTests, AServerThatDoesNotKnowAnAttributeGetsNoRequest)
    {
        Channel under_test;
        ResetForClients(under_test);

        const Connection client = ConnectWith(CLIENT, record_);

        uint32_t server = DRIVER;

        for (const minstd::string_view understands : {minstd::string_view(""), minstd::string_view("limits"), minstd::string_view("other")})
        {
            channel->Unbind(server);
            server = NextServer();
            CHECK_TRUE(channel->Bind(server, understands));
            CHECK_EQUAL(CHANNEL_NOT_PERMITTED, ClientCall(client, DriverEchoesAClient));
        }

        //  The channel is free for others, and for the client once its server knows the attribute.

        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(Connect(OTHER_CLIENT), DriverEchoesAClient));

        channel->Unbind(server);
        CHECK_TRUE(channel->Bind(NextServer(), "other limit"));
        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));
    }

    TEST(ChannelScopesOfTests, AClientThatIsGoneHasNoScopes)
    {
        Channel under_test;
        ResetForClients(under_test);

        Connection client = ConnectWith(CLIENT, record_);
        size_t length = 0;

        channel->Connect(*client);
        CHECK_EQUAL(CHANNEL_SUCCESS, channel->ScopesOf(CLIENT, minstd::byte_region(given.bytes_, sizeof(given.bytes_)), length));
        CHECK_EQUAL(record_.EntriesSize(), length);

        channel->Disconnect(minstd::move(client));
        CHECK_EQUAL(CHANNEL_NO_CLIENT, channel->ScopesOf(CLIENT, minstd::byte_region(given.bytes_, sizeof(given.bytes_)), length));
        CHECK_EQUAL(0U, length);
    }

    TEST(ChannelSwapTests, ARequestAfterASwapGoesByWhatTheNewDriverUnderstands)
    {
        Channel under_test;
        ResetSwap(under_test);

        RecordBuilder record;

        record.Entry(PROGRAM_ENTRY_CHANNEL, "echo");
        record.Attribute("limit", uint64_t{3});

        const Connection client = ConnectWith(CLIENT, record);

        CHECK_TRUE(channel->Bind(DRIVER, "limit"));
        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));

        CloseAdmission();
        CHECK_TRUE(channel->Rebind(DRIVER, OTHER_DRIVER, "other"));
        CHECK_TRUE(channel->BeginServing());
        CHECK_EQUAL(CHANNEL_NOT_PERMITTED, ClientCall(client, DriverEchoesAClient));

        CloseAdmission();
        CHECK_TRUE(channel->Rebind(OTHER_DRIVER, NextServer(), "limit"));
        CHECK_TRUE(channel->BeginServing());
        CHECK_EQUAL(CHANNEL_SUCCESS, ClientCall(client, DriverEchoesAClient));
    }

    TEST(ChannelSwapTests, PendingEventsAndClientExitsPassToTheNewDriver)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        CloseAdmission();
        channel->Signal();

        FakeWaitPolicy::current_ = &b;
        CHECK_EQUAL(CHANNEL_QUIESCE, channel->Receive(TIMEOUT));

        channel->Disconnect(make_dynamic_unique<task::ChannelConnection>(42));

        CHECK_TRUE(channel->Rebind(DRIVER, OTHER_DRIVER));
        CHECK_TRUE(channel->BeginServing());

        task::ChannelReceipt receipt;

        FakeWaitPolicy::current_ = &d;
        CHECK_EQUAL(CHANNEL_CLIENT_EXITED, channel->ReceiveFrom(0, receipt));
        CHECK_EQUAL(42U, receipt.client_);
        CHECK_EQUAL(CHANNEL_EVENT, channel->Receive(TIMEOUT));
    }

    TEST(ChannelSwapTests, CallersStayParkedWhenTheDriverDiesAndItsSuccessorLetsThemIn)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        CloseAdmission();

        a.on_block_ = [](FakeTask &)
        {
            channel->Unbind(DRIVER);
            FakeWaitPolicy::now_ticks_ += 5 * TIMEOUT.count();

            a.on_block_ = [](FakeTask &)
            {
                CHECK_TRUE(channel->Bind(OTHER_DRIVER));
                a.on_block_ = DriverEchoes;
                CHECK_TRUE(channel->BeginServing());
            };
        };

        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));
        CHECK_EQUAL(OTHER_DRIVER, channel->Server());
    }

    //  The driver exits with A's request in hand, or before A has claimed the channel, and another serves next.

    void TheDriverExitsHoldingTheRequest(FakeTask &)
    {
        FakeWaitPolicy::current_ = &b;
        received = channel->Receive(TIMEOUT);
        channel->Unbind(DRIVER);
        FakeWaitPolicy::current_ = &a;
    }

    void ASuccessorServes(FakeTask &)
    {
        FakeWaitPolicy::now_ticks_ += 5 * TIMEOUT.count();
        CHECK_TRUE(channel->Bind(OTHER_DRIVER));
        a.on_block_ = DriverEchoes;
        CHECK_TRUE(channel->BeginServing());
    }

    TEST(ChannelSwapTests, AnExitFailsTheCallInHandAndParksTheNextForTheSuccessor)
    {
        Channel under_test;
        ResetSwap(under_test);

        channel->ParkWhenServerExits(microseconds(PARKED_FOR));
        CHECK_TRUE(channel->Bind(DRIVER));

        a.on_block_ = TheDriverExitsHoldingTheRequest;
        CHECK_EQUAL(CHANNEL_SERVER_EXITED, PlainCall(a));
        CHECK_TRUE(channel->AdmissionClosed());

        a.on_block_ = ASuccessorServes;
        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));
        CHECK_EQUAL(OTHER_DRIVER, channel->Server());
        CHECK_FALSE(channel->AdmissionClosed());
    }

    TEST(ChannelSwapTests, CallersParkFromTheExitNotTheRelease)
    {
        Channel under_test;
        ResetSwap(under_test);

        channel->ParkWhenServerExits(microseconds(PARKED_FOR));
        CHECK_TRUE(channel->Bind(DRIVER));

        channel->ServerExiting(OTHER_DRIVER);
        CHECK_FALSE(channel->AdmissionClosed());

        channel->ServerExiting(DRIVER);
        CHECK_TRUE(channel->AdmissionClosed());
        CHECK_EQUAL(DRIVER, channel->Server());

        a.on_block_ = [](FakeTask &blocked)
        {
            channel->Unbind(DRIVER);
            ASuccessorServes(blocked);
        };

        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));
        CHECK_EQUAL(OTHER_DRIVER, channel->Server());

        channel->ParkWhenServerExits(microseconds(0));
        channel->ServerExiting(OTHER_DRIVER);
        CHECK_FALSE(channel->AdmissionClosed());
    }

    TEST(ChannelSwapTests, AnExitParksNobodyUnlessAskedTo)
    {
        Channel under_test;
        ResetSwap(under_test);

        CHECK_TRUE(channel->Bind(DRIVER));
        channel->Unbind(DRIVER);
        CHECK_FALSE(channel->AdmissionClosed());
        CHECK_EQUAL(CHANNEL_NO_SERVER, PlainCall(a));

        channel->ParkWhenServerExits(microseconds(PARKED_FOR));
        channel->ParkWhenServerExits(microseconds(0));
        CHECK_TRUE(channel->Bind(DRIVER));
        channel->Unbind(DRIVER);
        CHECK_FALSE(channel->AdmissionClosed());

        //  Nor does the exit of a process that doesn't serve the channel.

        channel->ParkWhenServerExits(microseconds(PARKED_FOR));
        CHECK_TRUE(channel->Bind(DRIVER));
        channel->Unbind(OTHER_DRIVER);
        CHECK_FALSE(channel->AdmissionClosed());
    }

    TEST(ChannelSwapTests, CallersWaitForAFirstDriverButOneServingIsLeftAlone)
    {
        Channel under_test;
        ResetSwap(under_test);

        channel->CloseAdmissionUntilServed(FakeWaitPolicy::now_ticks_ + PARKED_FOR);
        CHECK_TRUE(channel->AdmissionClosed());

        a.on_block_ = ASuccessorServes;
        CHECK_EQUAL(CHANNEL_SUCCESS, PlainCall(a));

        channel->CloseAdmissionUntilServed(FakeWaitPolicy::now_ticks_ + PARKED_FOR);
        CHECK_FALSE(channel->AdmissionClosed());
    }

    //  The driver exits while A copies its request in, so A claims the channel again.

    struct ExitingDriverMemory
    {
        static bool CopyFromCaller(void *to, const void *from, size_t length)
        {
            if (channel->Server() == DRIVER)
            {
                channel->Unbind(DRIVER);
                a.on_block_ = ASuccessorServes;
            }

            memcpy(to, from, length);
            return true;
        }

        static bool CopyToCaller(void *to, const void *from, size_t length)
        {
            memcpy(to, from, length);
            return true;
        }
    };

    TEST(ChannelSwapTests, ARequestNoDriverTookGoesToTheSuccessor)
    {
        Channel under_test;
        ResetSwap(under_test);

        channel->ParkWhenServerExits(microseconds(PARKED_FOR));
        CHECK_TRUE(channel->Bind(DRIVER));

        const task::ChannelConnection client(42);
        const uint8_t request[2] = {1, 2};
        uint8_t reply[8] = {};
        task::ChannelCall call;

        call.request = request;
        call.request_length = sizeof(request);
        call.reply = reply;
        call.reply_capacity = sizeof(reply);

        FakeWaitPolicy::current_ = &a;
        CHECK_EQUAL(CHANNEL_SUCCESS, channel->CallAs<ExitingDriverMemory>(client, call, 0));
        CHECK_EQUAL(2, received);
        CHECK_EQUAL(OTHER_DRIVER, channel->Server());
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelEventTests)
    {};
#pragma GCC diagnostic pop

    //  What a client was told.

    class CountingSink final : public task::ChannelEventSink
    {
    public:
        void Raise(uint64_t events) override
        {
            count_++;
            events_ |= events;
        }

        uint32_t count_ = 0;
        uint64_t events_ = 0;
    };

    constexpr uint64_t EVENT = 0x10;

    TEST(ChannelEventTests, TheDriverNotifiesOnlyTheClientItNames)
    {
        Channel under_test;
        ResetForClients(under_test);

        CountingSink sinks[3];
        Connection clients[3];

        for (uint32_t i = 0; i < 3; i++)
        {
            clients[i] = make_dynamic_unique<task::ChannelConnection>(CLIENT + i, sinks[i], EVENT << i);
            channel->Connect(*clients[i]);
        }

        for (uint32_t i = 0; i < 3; i++)
        {
            CHECK_TRUE(channel->NotifyClient(CLIENT + i));
            CHECK_EQUAL(1U, sinks[i].count_);
            CHECK_TRUE(sinks[i].events_ == (EVENT << i));
        }

        CHECK_FALSE(channel->NotifyClient(CLIENT + 3));

        //  From the middle, the end and the front of the list.

        const uint32_t order[] = {1, 0, 2};

        for (uint32_t i : order)
        {
            channel->Disconnect(minstd::move(clients[i]));
            CHECK_FALSE(channel->NotifyClient(CLIENT + i));
        }

        CHECK_EQUAL(3U, sinks[0].count_ + sinks[1].count_ + sinks[2].count_);
    }

    TEST(ChannelEventTests, ClientsHearOfEachDriversExitAndItsSuccessorsFirstReceive)
    {
        Channel under_test;
        ResetForClients(under_test);

        CountingSink sink;
        Connection client = make_dynamic_unique<task::ChannelConnection>(CLIENT, sink, EVENT);

        channel->Connect(*client);
        channel->Connect(*client);
        channel->BeginServing();
        CHECK_EQUAL(1U, sink.count_);

        channel->BeginServing();
        CHECK_EQUAL(1U, sink.count_);

        channel->Unbind(OTHER_DRIVER);
        CHECK_EQUAL(1U, sink.count_);

        channel->Unbind(DRIVER);
        CHECK_EQUAL(2U, sink.count_);

        CHECK_TRUE(channel->Bind(OTHER_DRIVER));
        CHECK_EQUAL(2U, sink.count_);
        channel->BeginServing();
        CHECK_EQUAL(3U, sink.count_);

        //  A swap.

        channel->CloseAdmission(FakeWaitPolicy::now_ticks_ + 1000);
        CHECK_TRUE(channel->Rebind(OTHER_DRIVER, DRIVER));
        channel->Unbind(OTHER_DRIVER);
        CHECK_EQUAL(3U, sink.count_);
        channel->BeginServing();
        CHECK_EQUAL(4U, sink.count_);

        channel->Disconnect(minstd::move(client));
        channel->Unbind(DRIVER);
        CHECK_EQUAL(4U, sink.count_);
    }

    TEST(ChannelEventTests, AClientLeavesTheListWithNoDriverToTell)
    {
        Channel under_test;
        ResetForClients(under_test);

        CountingSink sink;
        Connection client = make_dynamic_unique<task::ChannelConnection>(CLIENT, sink, EVENT);

        channel->Connect(*client);
        channel->Unbind(DRIVER);
        channel->Disconnect(minstd::move(client));

        CHECK_TRUE(channel->Bind(DRIVER));
        channel->BeginServing();
        CHECK_EQUAL(1U, sink.count_);
        CHECK_FALSE(channel->NotifyClient(CLIENT));
    }

    using EventSet = task::BasicEventSet<FakeWaitPolicy>;

    EventSet *events = nullptr;

    TEST(ChannelEventTests, EventsMergeUntilAWaitTakesThemAll)
    {
        Channel under_test;
        Reset(under_test);

        EventSet set;
        uint64_t taken = 0;

        set.Raise(1);
        set.Raise(4);
        set.Raise(1);
        CHECK_EQUAL(CHANNEL_SUCCESS, set.Wait(0, taken));
        CHECK_TRUE(taken == 5);
        CHECK_EQUAL(0U, a.blocks_);
        CHECK_TRUE(set.Take() == 0);

        set.Raise(2);
        CHECK_TRUE(set.Take() == 2);
        CHECK_EQUAL(CHANNEL_TIMED_OUT, set.Wait(FakeWaitPolicy::now_ticks_ + 100, taken));
        CHECK_TRUE(taken == 0);
    }

    TEST(ChannelEventTests, AnEventOrAKillEndsAWait)
    {
        Channel under_test;
        Reset(under_test);

        EventSet set;
        uint64_t taken = 0;

        events = &set;
        a.on_block_ = [](FakeTask &) { events->Raise(8); };
        CHECK_EQUAL(CHANNEL_SUCCESS, set.Wait(0, taken));
        CHECK_TRUE(taken == 8);
        CHECK_EQUAL(1U, a.blocks_);

        a.on_block_ = Kill;
        CHECK_EQUAL(CHANNEL_INTERRUPTED, set.Wait(0, taken));
        CHECK_TRUE(taken == 0);
    }
}
