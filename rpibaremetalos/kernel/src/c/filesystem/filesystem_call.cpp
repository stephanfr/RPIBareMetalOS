// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem/filesystem_call.h"

#include <chrono>

#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"

namespace
{
    //  Longer than the service takes to give up on the SD card's driver, with its retries.

    constexpr minstd::chrono::milliseconds CALL_TIMEOUT(120000);

    constexpr uint32_t ATTEMPTS = 3;

    //  The channel's interface takes an address, which a byte_region gives only through its view.

    FilesystemAnswer CallOnce(const FilesystemRequest &request, minstd::byte_region data)
    {
        FilesystemAnswer answer;
        task::ChannelCall call;

        call.request = &request;
        call.request_length = sizeof(request);
        call.reply = &answer.reply_;
        call.reply_capacity = sizeof(answer.reply_);
        call.data_in = const_cast<uint8_t *>(data.view().data());
        call.data_in_capacity = data.length();

        answer.channel_ = GetChannel(ChannelId::FILESYSTEM).Call(call, CALL_TIMEOUT);
        answer.data_length_ = call.data_in_length;

        if ((answer.channel_ == CHANNEL_SUCCESS) && (call.reply_length != sizeof(answer.reply_)))
        {
            answer.reply_ = {.result = FILESYSTEM_FAILED};
        }

        if (answer.channel_ == CHANNEL_TIMED_OUT)
        {
            RestartDriver(DriverId::FILESYSTEM);
        }

        return answer;
    }
}

FilesystemAnswer AskFilesystem(const FilesystemRequest &request, minstd::byte_region data)
{
    FilesystemAnswer answer;

    for (uint32_t attempt = 0; (attempt < ATTEMPTS) && ((answer.channel_ == CHANNEL_NO_SERVER) || (answer.channel_ == CHANNEL_SERVER_EXITED)); attempt++)
    {
        answer = CallOnce(request, data);
    }

    return answer;
}

FilesystemAnswer ChangeFilesystem(const FilesystemRequest &request)
{
    FilesystemAnswer answer;

    for (uint32_t attempt = 0; (attempt < ATTEMPTS) && (answer.channel_ == CHANNEL_NO_SERVER); attempt++)
    {
        answer = CallOnce(request, {});
    }

    return answer;
}
