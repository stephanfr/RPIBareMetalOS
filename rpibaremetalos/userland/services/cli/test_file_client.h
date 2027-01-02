// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

#include "channel_handle.h"
#include "filesystem.h"

struct FileAnswer
{
    int channel_ = CHANNEL_NOT_FOUND;
    FilesystemReply reply_ = {};
    size_t data_length_ = 0;

    bool Gave(int32_t result) const
    {
        return (channel_ == CHANNEL_SUCCESS) && (reply_.result == result) && (data_length_ == reply_.length);
    }
};

//  The service's client, with a buffer of its own for the answers' data.

class TestFileClient
{
public:
    using data_type = minstd::array<uint8_t, FILESYSTEM_DATA_SIZE>;

    explicit TestFileClient(data_type &data)
        : data_(data)
    {
    }

    data_type &Data()
    {
        return data_;
    }

    FileAnswer Volume(uint32_t volume)
    {
        return Ask({.operation = FILESYSTEM_VOLUME, .volume = volume});
    }

    FileAnswer Open(minstd::string_view path, uint32_t flags = 0, uint32_t volume = FILESYSTEM_BOOT_VOLUME)
    {
        return AskAbout(path, {.operation = FILESYSTEM_OPEN, .volume = volume, .flags = flags});
    }

    FileAnswer List(minstd::string_view path, uint64_t first)
    {
        return AskAbout(path, {.operation = FILESYSTEM_LIST, .volume = FILESYSTEM_BOOT_VOLUME, .offset = first});
    }

    FileAnswer Read(uint64_t handle, uint64_t offset, uint32_t length)
    {
        return Ask({.operation = FILESYSTEM_READ, .handle = handle, .offset = offset, .length = length});
    }

    //  'length' bytes of Data().

    FileAnswer Write(uint64_t handle, uint64_t offset, uint32_t length)
    {
        return Ask({.operation = FILESYSTEM_WRITE, .handle = handle, .offset = offset, .length = length}, sizeof(FilesystemRequest), length);
    }

    //  One of the changes to a directory.

    FileAnswer Change(uint32_t operation, minstd::string_view path, minstd::string_view new_name = {})
    {
        FilesystemRequest request = {.operation = operation, .volume = FILESYSTEM_BOOT_VOLUME, .new_name_length = static_cast<uint32_t>(new_name.length())};

        memcpy(request.path + path.length(), new_name.data(), new_name.length());

        return AskAbout(path, request);
    }

    FileAnswer Close(uint64_t handle)
    {
        return Ask({.operation = FILESYSTEM_CLOSE, .handle = handle});
    }

    FileAnswer Ask(const FilesystemRequest &request, size_t request_length = sizeof(FilesystemRequest), size_t data_length = 0)
    {
        static ChannelHandle channel_handle(CHANNEL_NAME_FILESYSTEM);

        FileAnswer answer;
        const minstd::optional<uint32_t> channel = channel_handle.Connect();

        if (!channel)
        {
            return answer;
        }

        ChannelClientCall call = {.request = &request,
                                  .request_length = request_length,
                                  .reply = &answer.reply_,
                                  .reply_capacity = sizeof(answer.reply_),
                                  .data_out = data_.data(),
                                  .data_out_length = data_length,
                                  .data_in = data_.data(),
                                  .data_in_capacity = data_.size(),
                                  .timeout_microseconds = 30000000};

        answer.channel_ = sc_ChannelCall(*channel, &call);
        answer.data_length_ = call.data_in_length;

        return answer;
    }

private:
    data_type &data_;

    FileAnswer AskAbout(minstd::string_view path, FilesystemRequest request)
    {
        request.path_length = static_cast<uint32_t>(path.length());
        memcpy(request.path, path.data(), minstd::min(path.length(), sizeof(request.path)));

        return Ask(request);
    }
};
