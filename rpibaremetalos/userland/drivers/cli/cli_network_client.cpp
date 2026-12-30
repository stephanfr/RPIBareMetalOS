// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The program's own part of net/network_client.h and net/network_calls.h.

#include "net/network_client.h"

#include <optional>

#include "events.h"
#include "net/network_calls.h"
#include "system_calls.h"

namespace
{
    //  The least after which the kernel restarts a service that didn't answer.

    constexpr uint64_t CALL_TIMEOUT_US = CHANNEL_HUNG_US;

    //  Empty if the kernel refused, which it does only to a program without the right.

    minstd::optional<uint32_t> Channel()
    {
        static minstd::optional<uint32_t> channel;

        uint32_t handle;
        uint64_t data_size;

        if (!channel && (sc_ChannelConnect(CHANNEL_NAME_NETWORK, &handle, &data_size) == CHANNEL_SUCCESS))
        {
            channel = handle;
        }

        return channel;
    }
} // namespace

NetworkAnswer AskNetwork(const NetworkRequest &request, minstd::byte_view data, minstd::byte_region received)
{
    NetworkAnswer answer;
    const minstd::optional<uint32_t> channel = Channel();

    if (!channel)
    {
        return answer;
    }

    //  The call takes an address, which a byte_region gives only through its view.

    ChannelClientCall call = {.request = &request,
                              .request_length = sizeof(request),
                              .reply = &answer.reply_,
                              .reply_capacity = sizeof(answer.reply_),
                              .data_out = data.data(),
                              .data_out_length = data.length(),
                              .data_in = const_cast<uint8_t *>(received.view().data()),
                              .data_in_capacity = received.length(),
                              .timeout_microseconds = CALL_TIMEOUT_US};

    answer.channel_ = sc_ChannelCall(*channel, &call);

    if (answer.channel_ == CHANNEL_TIMED_OUT)
    {
        sc_ServerRestart(*channel);
    }
    else if ((answer.channel_ == CHANNEL_SUCCESS) &&
             ((call.reply_length != sizeof(answer.reply_)) || (answer.reply_.length != call.data_in_length) || (call.data_in_length > received.length())))
    {
        answer.reply_ = {.result = NETWORK_BAD_REQUEST};
    }

    return answer;
}

//  A change since 'seen' is still in the program's event word, and ends the wait at once.

uint32_t NetworkChanges()
{
    return 0;
}

void AwaitNetworkChange(uint32_t, minstd::chrono::microseconds timeout)
{
    AwaitEvent(static_cast<uint64_t>(timeout.count()));
}

NetworkValue<uint32_t> NetworkInterfaceNumber(minstd::string_view name)
{
    for (uint32_t number = 1;; number++)
    {
        const NetworkValue<NetworkInterface> interface = GetNetworkInterface(number);

        if (!interface)
        {
            return minstd::unexpected(interface.result_code());
        }

        if (minstd::string_view(interface->name) == name)
        {
            return number;
        }
    }
}
