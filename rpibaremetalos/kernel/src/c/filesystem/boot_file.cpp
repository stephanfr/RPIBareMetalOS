// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem/boot_file.h"

#include <string.h>

#include <chrono>

#include "devices/log.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"
#include "uapi/filesystem.h"

namespace
{
    using minstd::chrono::milliseconds;

    //  Longer than the service takes to give up on the SD card's driver, with its retries.

    constexpr milliseconds CALL_TIMEOUT(120000);

    constexpr uint32_t ATTEMPTS = 3;

    //  The kernel's tasks share one client's files, which they hold only while they load something.

    constexpr milliseconds FILES_POLL(20);
    constexpr uint32_t MAX_FILES_POLLS = 500;

    struct Answer
    {
        int channel_ = CHANNEL_NO_SERVER;
        FilesystemReply reply_ = {};
        size_t data_length_ = 0;

        bool Gave(int32_t result) const
        {
            return (channel_ == CHANNEL_SUCCESS) && (reply_.result == result);
        }
    };

    //  A call that a restart cuts short is made again.  The channel's interface takes an address, which a byte_region gives only
    //      through its view.

    Answer Ask(const FilesystemRequest &request, minstd::byte_region data = {})
    {
        Answer answer;

        for (uint32_t attempt = 0; attempt < ATTEMPTS; attempt++)
        {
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

            if ((answer.channel_ != CHANNEL_SERVER_EXITED) && (answer.channel_ != CHANNEL_NO_SERVER))
            {
                break;
            }
        }

        return answer;
    }
}

minstd::string_view ToString(BootFileResultCode code)
{
    switch (code)
    {
    case BootFileResultCode::SUCCESS:
        return "success";
    case BootFileResultCode::NOT_FOUND:
        return "no such file";
    case BootFileResultCode::UNREADABLE:
        return "unreadable";
    }

    return "unknown";
}

BootFile::OpenResult BootFile::Open(minstd::string_view path)
{
    path_string absolute;

    if (path.empty() || (path[0] != '/'))
    {
        absolute.push_back('/');
    }

    if (absolute.length() + path.length() > absolute.max_size())
    {
        return minstd::unexpected(BootFileResultCode::NOT_FOUND);
    }

    absolute.append(path.data(), path.length());

    BootFile file(absolute);
    const BootFileResultCode opened = file.OpenHandle();

    if (opened != BootFileResultCode::SUCCESS)
    {
        return minstd::unexpected(opened);
    }

    return minstd::move(file);
}

BootFile::BootFile(BootFile &&other)
    : path_(other.path_),
      handle_(other.handle_),
      size_(other.size_)
{
    other.handle_ = NOT_OPEN;
}

BootFile::~BootFile()
{
    if (handle_ != NOT_OPEN)
    {
        Ask({.operation = FILESYSTEM_CLOSE, .handle = handle_});
    }
}

BootFileResultCode BootFile::OpenHandle()
{
    FilesystemRequest request = {.operation = FILESYSTEM_OPEN, .volume = FILESYSTEM_BOOT_VOLUME, .path_length = static_cast<uint32_t>(path_.length())};

    static_assert(MAX_FILENAME_LENGTH + 1 <= FILESYSTEM_PATH_MAX);
    memcpy(request.path, path_.c_str(), path_.length());

    Answer opened = Ask(request);

    for (uint32_t polls = 0; opened.Gave(FILESYSTEM_TOO_MANY_FILES) && (polls < MAX_FILES_POLLS); polls++)
    {
        task::Task::GetTask().SleepFor(FILES_POLL);
        opened = Ask(request);
    }

    if (opened.Gave(FILESYSTEM_NOT_FOUND) || opened.Gave(FILESYSTEM_BAD_PATH))
    {
        return BootFileResultCode::NOT_FOUND;
    }

    if (!opened.Gave(FILESYSTEM_SUCCESS))
    {
        LogError("'%s' could not be opened: channel result %d, the service's %d\n", path_.c_str(), opened.channel_, opened.reply_.result);
        return BootFileResultCode::UNREADABLE;
    }

    handle_ = opened.reply_.handle;
    size_ = opened.reply_.size;

    return BootFileResultCode::SUCCESS;
}

BootFile::ReadResult BootFile::Read(uint64_t offset, minstd::byte_region destination)
{
    size_t total = 0;

    while ((total < destination.length()) && (offset + total < size_))
    {
        const minstd::byte_region chunk = destination.subregion(total, FILESYSTEM_DATA_SIZE);
        const FilesystemRequest request = {.operation = FILESYSTEM_READ,
                                           .handle = handle_,
                                           .offset = offset + total,
                                           .length = static_cast<uint32_t>(chunk.length())};
        const Answer read = Ask(request, chunk);

        if (read.Gave(FILESYSTEM_STALE_HANDLE))
        {
            const uint64_t old_size = size_;

            handle_ = NOT_OPEN;

            const BootFileResultCode reopened = OpenHandle();

            if (reopened != BootFileResultCode::SUCCESS)
            {
                return minstd::unexpected(reopened);
            }

            if (size_ != old_size)
            {
                LogError("'%s' changed while it was read\n", path_.c_str());
                return minstd::unexpected(BootFileResultCode::UNREADABLE);
            }

            continue;
        }

        //  No bytes before the end would have this loop for ever.

        if (!read.Gave(FILESYSTEM_SUCCESS) || (read.data_length_ == 0))
        {
            LogError("'%s' could not be read at byte %lu: channel result %d, the service's %d\n", path_.c_str(),
                     static_cast<unsigned long>(offset + total), read.channel_, read.reply_.result);
            return minstd::unexpected(BootFileResultCode::UNREADABLE);
        }

        total += read.data_length_;
    }

    return total;
}
