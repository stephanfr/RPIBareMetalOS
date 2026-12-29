// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "card_volume.h"

#include <string.h>

#include <algorithm>
#include <bytes>
#include <optional>

#include "system_calls.h"

namespace
{
    using Code = VolumeResultCode;

    //  Longer than the service takes to give up on the SD card's driver, with its retries.

    constexpr uint64_t CALL_TIMEOUT_US = 120000000;

    constexpr uint32_t ATTEMPTS = 3;

    struct FilesystemAnswer
    {
        int channel_ = CHANNEL_NO_SERVER;
        FilesystemReply reply_ = {};
        size_t data_length_ = 0;
    };

    //  Empty if the kernel refused, which it does only to a program without the right.

    minstd::optional<uint32_t> Channel()
    {
        static minstd::optional<uint32_t> channel;

        uint32_t handle;
        uint64_t data_size;

        if (!channel && (sc_ChannelConnect(CHANNEL_NAME_FILESYSTEM, &handle, &data_size) == CHANNEL_SUCCESS))
        {
            channel = handle;
        }

        return channel;
    }

    FilesystemAnswer CallOnce(uint32_t channel, const FilesystemRequest &request, minstd::byte_region data)
    {
        FilesystemAnswer answer;

        //  The call takes an address, which a byte_region gives only through its view.

        ChannelClientCall call = {.request = &request,
                                  .request_length = sizeof(request),
                                  .reply = &answer.reply_,
                                  .reply_capacity = sizeof(answer.reply_),
                                  .data_in = const_cast<uint8_t *>(data.view().data()),
                                  .data_in_capacity = data.length(),
                                  .timeout_microseconds = CALL_TIMEOUT_US};

        answer.channel_ = sc_ChannelCall(channel, &call);
        answer.data_length_ = minstd::min<size_t>(call.data_in_length, data.length());

        if ((answer.channel_ == CHANNEL_SUCCESS) && (call.reply_length != sizeof(answer.reply_)))
        {
            answer.reply_ = {.result = FILESYSTEM_FAILED};
        }

        if (answer.channel_ == CHANNEL_TIMED_OUT)
        {
            sc_ServerRestart(channel);
        }

        return answer;
    }

    //  A change that the service may have made before it exited isn't asked for again.

    typedef enum class Repeat : uint32_t
    {
        IF_NOT_RECEIVED = 0,
        ALWAYS,
    } Repeat;

    FilesystemAnswer Call(const FilesystemRequest &request, minstd::byte_region data, Repeat repeat)
    {
        FilesystemAnswer answer;

        const minstd::optional<uint32_t> channel = Channel();

        if (!channel)
        {
            return answer;
        }

        for (uint32_t attempt = 0; attempt < ATTEMPTS; attempt++)
        {
            answer = CallOnce(*channel, request, data);

            if ((answer.channel_ != CHANNEL_NO_SERVER) && ((answer.channel_ != CHANNEL_SERVER_EXITED) || (repeat != Repeat::ALWAYS)))
            {
                break;
            }
        }

        return answer;
    }

    FilesystemAnswer AskFilesystem(const FilesystemRequest &request, minstd::byte_region data = {})
    {
        return Call(request, data, Repeat::ALWAYS);
    }

    FilesystemAnswer ChangeFilesystem(const FilesystemRequest &request)
    {
        return Call(request, {}, Repeat::IF_NOT_RECEIVED);
    }

    Code CodeOf(const FilesystemAnswer &answer)
    {
        if (answer.channel_ != CHANNEL_SUCCESS)
        {
            return ((answer.channel_ == CHANNEL_SERVER_EXITED) || (answer.channel_ == CHANNEL_TIMED_OUT)) ? Code::INTERRUPTED : Code::UNAVAILABLE;
        }

        switch (answer.reply_.result)
        {
        case FILESYSTEM_SUCCESS:
            return Code::SUCCESS;
        case FILESYSTEM_NO_SUCH_VOLUME:
            return Code::NO_SUCH_VOLUME;
        case FILESYSTEM_NOT_FOUND:
            return Code::NOT_FOUND;
        case FILESYSTEM_BAD_PATH:
            return Code::BAD_PATH;
        case FILESYSTEM_ALREADY_EXISTS:
            return Code::ALREADY_EXISTS;
        case FILESYSTEM_BUSY:
            return Code::IN_USE;
        case FILESYSTEM_NOT_EMPTY:
            return Code::NOT_EMPTY;
        case FILESYSTEM_READ_ONLY:
            return Code::READ_ONLY;
        case FILESYSTEM_FULL:
            return Code::FULL;
        case FILESYSTEM_IO_FAILED:
            return Code::IO_FAILED;
        default:
            return Code::FAILED;
        }
    }

    //  Empty if the names don't fit.

    minstd::optional<FilesystemRequest> RequestAbout(uint32_t operation, uint32_t volume, minstd::string_view path, minstd::string_view new_name = {})
    {
        if ((path.length() > FILESYSTEM_PATH_MAX) || (new_name.length() > FILESYSTEM_PATH_MAX - path.length()))
        {
            return minstd::nullopt;
        }

        FilesystemRequest request = {.operation = operation,
                                     .volume = volume,
                                     .path_length = static_cast<uint32_t>(path.length()),
                                     .new_name_length = static_cast<uint32_t>(new_name.length())};

        memcpy(request.path, path.data(), path.length());
        memcpy(request.path + path.length(), new_name.data(), new_name.length());

        return request;
    }
}

minstd::string_view ToString(VolumeResultCode code)
{
    switch (code)
    {
    case Code::SUCCESS:
        return "success";
    case Code::NO_SUCH_VOLUME:
        return "no such filesystem";
    case Code::NOT_FOUND:
        return "not found";
    case Code::BAD_PATH:
        return "not a valid name";
    case Code::ALREADY_EXISTS:
        return "the name is in use";
    case Code::IN_USE:
        return "the file is open";
    case Code::NOT_EMPTY:
        return "the directory is not empty";
    case Code::READ_ONLY:
        return "read only";
    case Code::FULL:
        return "the filesystem is full";
    case Code::IO_FAILED:
        return "the SD card failed";
    case Code::INTERRUPTED:
        return "the filesystem service stopped before it answered";
    case Code::UNAVAILABLE:
        return "the filesystem service is not running";
    case Code::FAILED:
        return "failed";
    }

    return "unknown";
}

CardVolume::NameResult CardVolume::Name() const
{
    minstd::array<uint8_t, MAX_FILENAME_LENGTH> name;
    const FilesystemAnswer answer = AskFilesystem({.operation = FILESYSTEM_VOLUME, .volume = number_}, minstd::byte_region(name));

    if (const Code code = CodeOf(answer); code != Code::SUCCESS)
    {
        return minstd::unexpected(code);
    }

    return name_type(reinterpret_cast<const char *>(name.data()), answer.data_length_);
}

//  A listing from past the end finds the directory and returns none of it.

VolumeResultCode CardVolume::FindDirectory(minstd::string_view path) const
{
    auto request = RequestAbout(FILESYSTEM_LIST, number_, path);

    if (!request)
    {
        return Code::BAD_PATH;
    }

    request->offset = UINT64_MAX;

    return CodeOf(AskFilesystem(*request));
}

CardVolume::CountResult CardVolume::ReadEntries(minstd::string_view path, uint64_t first, entry_page &page) const
{
    auto request = RequestAbout(FILESYSTEM_LIST, number_, path);

    if (!request)
    {
        return minstd::unexpected(Code::BAD_PATH);
    }

    request->offset = first;

    const FilesystemAnswer answer = AskFilesystem(*request, minstd::byte_region(reinterpret_cast<uint8_t *>(page.data()), sizeof(page)));

    if (const Code code = CodeOf(answer); code != Code::SUCCESS)
    {
        return minstd::unexpected(code);
    }

    return answer.data_length_ / sizeof(FilesystemEntry);
}

//  The service's word: its name may not end.

VolumeEntry CardVolume::EntryOf(const FilesystemEntry &entry)
{
    return {.name_ = minstd::string_view(entry.name, strnlen(entry.name, sizeof(entry.name))), .size_ = entry.size, .attributes_ = entry.attributes};
}

VolumeResultCode CardVolume::CreateFile(minstd::string_view path) const
{
    auto request = RequestAbout(FILESYSTEM_OPEN, number_, path);

    if (!request)
    {
        return Code::BAD_PATH;
    }

    request->flags = FILESYSTEM_OPEN_CREATE;

    const FilesystemAnswer opened = ChangeFilesystem(*request);
    const Code code = CodeOf(opened);

    if (code == Code::SUCCESS)
    {
        CloseFile(opened.reply_.handle);
    }

    return code;
}

CardVolume::OpenResult CardVolume::OpenFile(minstd::string_view path) const
{
    const auto request = RequestAbout(FILESYSTEM_OPEN, number_, path);

    if (!request)
    {
        return minstd::unexpected(Code::BAD_PATH);
    }

    const FilesystemAnswer opened = AskFilesystem(*request);

    if (const Code code = CodeOf(opened); code != Code::SUCCESS)
    {
        return minstd::unexpected(code);
    }

    return opened.reply_.handle;
}

CardVolume::CountResult CardVolume::ReadOpenFile(uint64_t handle, uint64_t offset, minstd::byte_region into)
{
    const FilesystemAnswer read = AskFilesystem({.operation = FILESYSTEM_READ, .handle = handle, .offset = offset, .length = static_cast<uint32_t>(into.length())}, into);

    if (const Code code = CodeOf(read); code != Code::SUCCESS)
    {
        return minstd::unexpected(code);
    }

    return read.data_length_;
}

void CardVolume::CloseFile(uint64_t handle)
{
    AskFilesystem({.operation = FILESYSTEM_CLOSE, .handle = handle});
}

VolumeResultCode CardVolume::CreateDirectory(minstd::string_view path) const
{
    return Change(FILESYSTEM_CREATE_DIRECTORY, path);
}

VolumeResultCode CardVolume::DeleteFile(minstd::string_view path) const
{
    return Change(FILESYSTEM_DELETE_FILE, path);
}

VolumeResultCode CardVolume::DeleteDirectory(minstd::string_view path) const
{
    return Change(FILESYSTEM_DELETE_DIRECTORY, path);
}

VolumeResultCode CardVolume::RenameFile(minstd::string_view path, minstd::string_view new_name) const
{
    return Change(FILESYSTEM_RENAME_FILE, path, new_name);
}

VolumeResultCode CardVolume::RenameDirectory(minstd::string_view path, minstd::string_view new_name) const
{
    return Change(FILESYSTEM_RENAME_DIRECTORY, path, new_name);
}

VolumeResultCode CardVolume::Change(uint32_t operation, minstd::string_view path, minstd::string_view new_name) const
{
    const auto request = RequestAbout(operation, number_, path, new_name);

    return request ? CodeOf(ChangeFilesystem(*request)) : Code::BAD_PATH;
}
