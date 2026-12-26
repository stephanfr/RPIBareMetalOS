// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem/card_volume.h"

#include <string.h>

#include <bytes>
#include <optional>

#include "filesystem/filesystem_call.h"

namespace
{
    using Code = VolumeResultCode;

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

    if (opened.Gave(FILESYSTEM_SUCCESS))
    {
        AskFilesystem({.operation = FILESYSTEM_CLOSE, .handle = opened.reply_.handle});
    }

    return CodeOf(opened);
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
