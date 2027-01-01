// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <bytes>
#include <chrono>

#include "devices/physical_timer.h"
#include "uapi/network.h"

//  Requests to the network service (uapi/network.h), and waits for what it tells of.  The kernel and each program that asks have their
//      own AskNetwork(), NetworkChanges() and AwaitNetworkChange().  To the service all the kernel's tasks are one client.
//
//  They wait, so not from the program manager's task, which restarts the service, nor where the caller can't block.
//
//  A handle doesn't outlive the service's process: after an exit, or a swap that drops the state, it gives NETWORK_STALE_HANDLE.

struct NetworkAnswer
{
    int channel_ = CHANNEL_NO_SERVER;
    NetworkReply reply_ = {};

    bool Gave(int32_t result) const
    {
        return (channel_ == CHANNEL_SUCCESS) && (reply_.result == result);
    }
};

//  'data' goes with the request, and the reply's goes to 'received'.

NetworkAnswer AskNetwork(const NetworkRequest &request, minstd::byte_view data = {}, minstd::byte_region received = {});

//  How often something changed so far, and a wait for the next change after 'seen'.

uint32_t NetworkChanges();
void AwaitNetworkChange(uint32_t seen, minstd::chrono::microseconds timeout);

//  Until 'done', looked at again whenever something changed, or 'timeout' has passed.

template <typename Done>
bool AwaitNetworkUntil(minstd::chrono::milliseconds timeout, Done &&done)
{
    const auto deadline = PhysicalTimer::Now() + timeout;

    for (;;)
    {
        const uint32_t seen = NetworkChanges();

        if (done())
        {
            return true;
        }

        const auto now = PhysicalTimer::Now();

        if (now >= deadline)
        {
            return false;
        }

        AwaitNetworkChange(seen, minstd::chrono::duration_cast<minstd::chrono::microseconds>(deadline - now) + minstd::chrono::microseconds(1));
    }
}

//  Asks again whenever something changed, until the answer isn't NETWORK_WOULD_BLOCK or 'timeout' has passed.

inline NetworkAnswer AwaitNetwork(const NetworkRequest &request, minstd::chrono::milliseconds timeout, minstd::byte_view data = {},
                                  minstd::byte_region received = {})
{
    NetworkAnswer answer;

    (void)AwaitNetworkUntil(timeout, [&]()
                            {
                                answer = AskNetwork(request, data, received);
                                return !answer.Gave(NETWORK_WOULD_BLOCK);
                            });

    return answer;
}

//  In the kernel only.  Once, at boot, after InitializeChannels().

void InitializeNetworkClient();

//  In the kernel only.  Until a service serves the channel as another process than 'known'; that one.

uint32_t AwaitNewNetworkService(uint32_t known);
