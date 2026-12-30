// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The kernel's own part of devices/usb_calls.h.

#include "devices/usb_calls.h"

#include "services/program_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"

namespace
{
    //  A mass-storage command may wait for the device to become ready, and may need reset recovery.

    constexpr minstd::chrono::milliseconds CALL_TIMEOUT(5000);
} // namespace

UsbAnswer AskUsb(const UsbCall &call)
{
    //  A byte_region gives its address only through its view.

    task::ChannelCall request;

    request.request = call.request_.data();
    request.request_length = call.request_.length();
    request.reply = const_cast<uint8_t *>(call.reply_.view().data());
    request.reply_capacity = call.reply_.length();
    request.data_out = call.data_.data();
    request.data_out_length = call.data_.length();
    request.data_in = const_cast<uint8_t *>(call.received_.view().data());
    request.data_in_capacity = call.received_.length();

    const int result = GetChannel(ChannelId::USB).Call(request, CALL_TIMEOUT);

    if (result == CHANNEL_TIMED_OUT)
    {
        RestartProgram(ProgramId::USB);
    }

    if ((result == CHANNEL_SUCCESS) && (request.reply_length != call.reply_.length()))
    {
        return {.channel_result_ = CHANNEL_TOO_LONG, .received_ = 0};
    }

    return {.channel_result_ = result, .received_ = request.data_in_length};
}
