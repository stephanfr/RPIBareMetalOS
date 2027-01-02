// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem/boot_file.h"

#include <ctype.h>
#include <string.h>

#include <chrono>

#include "devices/log.h"
#include "filesystem/filesystem_call.h"
#include "platform/page_buffer.h"
#include "task/task_impl.h"

namespace
{
    using minstd::chrono::milliseconds;

    //  The kernel's tasks share one client's files, which they hold only while they load something.

    constexpr milliseconds FILES_POLL(20);
    constexpr uint32_t MAX_FILES_POLLS = 500;

    bool EndsWith(minstd::string_view text, minstd::string_view end)
    {
        return (text.length() >= end.length()) && (minstd::string_view(text.data() + text.length() - end.length(), end.length()) == end);
    }

    boot_file_name InLowerCase(const char *name, size_t length)
    {
        boot_file_name lower;

        for (size_t i = 0; i < length; i++)
        {
            lower.push_back(static_cast<char>(tolower(name[i])));
        }

        return lower;
    }

    bool ComesBefore(minstd::string_view first, minstd::string_view second)
    {
        for (size_t i = 0; (i < first.length()) && (i < second.length()); i++)
        {
            if (first[i] != second[i])
            {
                return static_cast<uint8_t>(first[i]) < static_cast<uint8_t>(second[i]);
            }
        }

        return first.length() < second.length();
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
        AskFilesystem({.operation = FILESYSTEM_CLOSE, .handle = handle_});
    }
}

BootFileResultCode BootFile::OpenHandle()
{
    FilesystemRequest request = {.operation = FILESYSTEM_OPEN, .volume = FILESYSTEM_BOOT_VOLUME, .path_length = static_cast<uint32_t>(path_.length())};

    static_assert(MAX_FILENAME_LENGTH + 1 <= FILESYSTEM_PATH_MAX);
    memcpy(request.path, path_.c_str(), path_.length());

    FilesystemAnswer opened = AskFilesystem(request);

    for (uint32_t polls = 0; opened.Gave(FILESYSTEM_TOO_MANY_FILES) && (polls < MAX_FILES_POLLS); polls++)
    {
        task::Task::GetTask().SleepFor(FILES_POLL);
        opened = AskFilesystem(request);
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
        const FilesystemAnswer read = AskFilesystem(request, chunk);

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

BootFileNameResult NextBootFile(minstd::string_view folder, minstd::string_view extension, minstd::string_view previous)
{
    const PageBuffer listing(FILESYSTEM_DATA_SIZE);

    if (!listing.Allocated() || (folder.length() > FILESYSTEM_PATH_MAX))
    {
        return minstd::unexpected(BootFileResultCode::UNREADABLE);
    }

    FilesystemRequest request = {.operation = FILESYSTEM_LIST, .volume = FILESYSTEM_BOOT_VOLUME, .path_length = static_cast<uint32_t>(folder.length())};

    memcpy(request.path, folder.data(), folder.length());

    boot_file_name next;

    for (;;)
    {
        const FilesystemAnswer listed = AskFilesystem(request, minstd::byte_region(listing.Data(), listing.Length()));

        if (!listed.Gave(FILESYSTEM_SUCCESS))
        {
            return minstd::unexpected(listed.Gave(FILESYSTEM_NOT_FOUND) ? BootFileResultCode::NOT_FOUND : BootFileResultCode::UNREADABLE);
        }

        const size_t count = listed.data_length_ / sizeof(FilesystemEntry);

        if (count == 0)
        {
            break;
        }

        for (size_t i = 0; i < count; i++)
        {
            FilesystemEntry entry;

            memcpy(&entry, listing.Data() + (i * sizeof(entry)), sizeof(entry));

            const boot_file_name lower = InLowerCase(entry.name, strnlen(entry.name, sizeof(entry.name)));
            const minstd::string_view name(lower.data(), lower.length());

            if ((entry.type == FILESYSTEM_ENTRY_FILE) && EndsWith(name, extension) && ComesBefore(previous, name) &&
                (next.empty() || ComesBefore(name, minstd::string_view(next.data(), next.length()))))
            {
                next = lower;
            }
        }

        request.offset += count;
    }

    return next.empty() ? BootFileNameResult(minstd::unexpected(BootFileResultCode::NOT_FOUND)) : BootFileNameResult(next);
}
