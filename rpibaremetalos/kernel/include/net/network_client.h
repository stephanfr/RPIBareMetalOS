// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <bytes>
#include <chrono>

#include "uapi/network.h"

//  The kernel's calls to the network service (uapi/network.h).  To the service all the kernel's tasks are one client.  They
//      wait, so not from the driver manager's task, which restarts the service, nor where the caller can't block.
//
//  A handle doesn't outlive the service's process: after a restart or a swap it gives NETWORK_STALE_HANDLE.

struct NetworkAnswer
{
    int channel_ = CHANNEL_NO_SERVER;
    NetworkReply reply_ = {};

    bool Gave(int32_t result) const
    {
        return (channel_ == CHANNEL_SUCCESS) && (reply_.result == result);
    }
};

//  Once, at boot, after InitializeChannels().

void InitializeNetworkClient();

//  'data' goes with the request, and the reply's goes to 'received'.

NetworkAnswer AskNetwork(const NetworkRequest &request, minstd::byte_view data = {}, minstd::byte_region received = {});

//  Asks again whenever something changed, until the answer isn't NETWORK_WOULD_BLOCK or 'timeout' has passed.

NetworkAnswer AwaitNetwork(const NetworkRequest &request, minstd::chrono::milliseconds timeout, minstd::byte_view data = {},
                           minstd::byte_region received = {});
