// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/network_client.h"

#include <atomic>

#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"
#include "task/wait_queue.h"

namespace
{
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;

    //  The service answers without waiting for the network, so one that takes this long is hung.

    constexpr milliseconds CALL_TIMEOUT(5000);

    class NetworkListener final : public task::ChannelListener
    {
    public:
        //  A new service's first post comes before it takes a request.

        void Posted(const uint8_t *, size_t) override
        {
            const uint32_t service = GetChannel(ChannelId::NETWORK).Server();

            if (service_.exchange(service, minstd::memory_order_acq_rel) != service)
            {
                (void)new_service_.WakeAll();
            }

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

        uint32_t AwaitNewService(uint32_t known)
        {
            (void)new_service_.Wait([this, known]() { return service_.load(minstd::memory_order_acquire) != known; }, task::WaitReason::EVENT);

            return service_.load(minstd::memory_order_acquire);
        }

    private:
        minstd::atomic<uint32_t> changes_{0};
        minstd::atomic<uint32_t> service_{0};       //  that posted last
        task::WaitQueue waiters_;
        task::WaitQueue new_service_;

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
    NetworkAnswer answer;

    (void)AwaitNetworkUntil(timeout, [&]()
                            {
                                answer = AskNetwork(request, data, received);
                                return !answer.Gave(NETWORK_WOULD_BLOCK);
                            });

    return answer;
}

uint32_t NetworkChanges()
{
    return listener.Changes();
}

void AwaitNetworkChange(uint32_t seen, microseconds timeout)
{
    listener.Await(seen, timeout);
}

uint32_t AwaitNewNetworkService(uint32_t known)
{
    return listener.AwaitNewService(known);
}
