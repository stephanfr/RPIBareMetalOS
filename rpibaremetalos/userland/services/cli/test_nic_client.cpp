// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "test_nic_client.h"

#include "channel_handle.h"
#include "system_calls.h"

namespace
{
    constexpr uint64_t CALL_TIMEOUT_US = 2000000;

    ChannelHandle channel_handle(CHANNEL_NAME_TEST_NIC);
} // namespace

int AskTestNic(const TestNicRequest &request, TestNicReply &reply)
{
    const minstd::optional<uint32_t> channel = channel_handle.Connect();

    if (!channel)
    {
        return CHANNEL_NOT_PERMITTED;
    }

    ChannelClientCall call = {.request = &request,
                              .request_length = sizeof(request),
                              .reply = &reply,
                              .reply_capacity = sizeof(reply),
                              .timeout_microseconds = CALL_TIMEOUT_US};

    const int result = sc_ChannelCall(*channel, &call);

    if ((result == CHANNEL_SUCCESS) && ((call.reply_length != sizeof(reply)) || (reply.result != 0)))
    {
        return CHANNEL_TOO_LONG;
    }

    return result;
}
