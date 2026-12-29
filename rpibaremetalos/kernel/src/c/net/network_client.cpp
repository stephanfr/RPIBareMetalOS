// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/network_client.h"

#include <atomic>

#include "devices/physical_timer.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"
#include "task/wait_queue.h"

namespace
{
    using minstd::chrono::duration_cast;
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;

    //  The service answers without waiting for the network, so one that takes this long is hung.

    constexpr milliseconds CALL_TIMEOUT(5000);

    class NetworkListener final : public task::ChannelListener
    {
    public:
        void Posted(const uint8_t *, size_t) override
        {
            Changed();
        }

        void Released() override
        {
            Changed();
        }

        uint32_t Changes() const
        {
            return changes_.load(minstd::memory_order_acquire);
        }

        //  Until there has been a change since 'seen' was read.

        void Await(uint32_t seen, microseconds timeout)
        {
            (void)waiters_.Wait([this, seen]() { return Changes() != seen; }, task::WaitReason::EVENT, timeout);
        }

    private:
        minstd::atomic<uint32_t> changes_{0};
        task::WaitQueue waiters_;

        void Changed()
        {
            changes_.fetch_add(1, minstd::memory_order_acq_rel);
            (void)waiters_.WakeAll();
        }
    };

    NetworkListener listener;
} // namespace

void InitializeNetworkClient()
{
    SetChannelListener(ChannelId::NETWORK, &listener);
}

NetworkAnswer AskNetwork(const NetworkRequest &request, minstd::byte_view data, minstd::byte_region received)
{
    NetworkAnswer answer;
    task::ChannelCall call;

    call.request = &request;
    call.request_length = sizeof(request);
    call.reply = &answer.reply_;
    call.reply_capacity = sizeof(answer.reply_);
    call.data_out = data.data();
    call.data_out_length = data.length();
    call.data_in = const_cast<uint8_t *>(received.view().data());       //  a byte_region gives its address only through its view
    call.data_in_capacity = received.length();

    answer.channel_ = GetChannel(ChannelId::NETWORK).Call(call, CALL_TIMEOUT);

    if (answer.channel_ == CHANNEL_TIMED_OUT)
    {
        RestartDriver(DriverId::NETWORK);
    }
    else if ((answer.channel_ == CHANNEL_SUCCESS) &&
             ((call.reply_length != sizeof(answer.reply_)) || (answer.reply_.length != call.data_in_length) || (call.data_in_length > received.length())))
    {
        answer.reply_ = {.result = NETWORK_BAD_REQUEST};
    }

    return answer;
}

NetworkAnswer AwaitNetwork(const NetworkRequest &request, milliseconds timeout, minstd::byte_view data, minstd::byte_region received)
{
    const auto deadline = PhysicalTimer::Now() + timeout;

    for (;;)
    {
        const uint32_t seen = listener.Changes();
        const NetworkAnswer answer = AskNetwork(request, data, received);
        const auto now = PhysicalTimer::Now();

        if (!answer.Gave(NETWORK_WOULD_BLOCK) || (now >= deadline))
        {
            return answer;
        }

        listener.Await(seen, duration_cast<microseconds>(deadline - now) + microseconds(1));
    }
}
