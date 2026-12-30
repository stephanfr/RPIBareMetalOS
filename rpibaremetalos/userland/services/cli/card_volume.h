// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <bytes>
#include <fixed_string>
#include <result>
#include <string_view>

#include "heaps.h"
#include "os_config.h"
#include "filesystem.h"

typedef enum class VolumeResultCode : uint32_t
{
    SUCCESS = 0,
    NO_SUCH_VOLUME,
    NOT_FOUND,
    BAD_PATH,
    ALREADY_EXISTS,
    IN_USE,
    NOT_EMPTY,
    READ_ONLY,
    FULL,
    IO_FAILED,
    INTERRUPTED,            //  the service exited: a change may have been made, or part of it
    UNAVAILABLE,
    FAILED,
} VolumeResultCode;

minstd::string_view ToString(VolumeResultCode code);

//  An entry of a directory.  Its text lasts for the visit.

struct VolumeEntry
{
    minstd::string_view name_;
    uint64_t size_;
    uint32_t attributes_;           //  FAT's
};

//  A volume of the SD card, by its number, through the filesystem service.  Paths are absolute.  Every call may wait for the
//      service, and for its successor when it restarts.

class CardVolume
{
private:
    using entry_page = minstd::array<FilesystemEntry, FILESYSTEM_DATA_SIZE / sizeof(FilesystemEntry)>;

    using file_page = minstd::array<uint8_t, FILESYSTEM_DATA_SIZE>;

public:
    using name_type = minstd::fixed_string<MAX_FILENAME_LENGTH>;
    using NameResult = minstd::value_result<VolumeResultCode, name_type>;

    explicit CardVolume(uint32_t number)
        : number_(number)
    {
    }

    NameResult Name() const;

    VolumeResultCode FindDirectory(minstd::string_view path) const;

    //  Calls visit(const VolumeEntry &) for each entry.

    template <typename Visit>
    VolumeResultCode VisitDirectory(minstd::string_view path, Visit visit) const
    {
        auto page = dynamic_new<entry_page>();

        if (!page)
        {
            return VolumeResultCode::FAILED;
        }

        for (uint64_t first = 0;;)
        {
            const CountResult count = ReadEntries(path, first, *page);

            if (!count || (*count == 0))
            {
                return count.result_code();
            }

            for (size_t i = 0; i < *count; i++)
            {
                visit(EntryOf((*page)[i]));
            }

            first += *count;
        }
    }

    //  As much of the file as 'contents' has room for.

    template <size_t N>
    VolumeResultCode ReadFile(minstd::string_view path, minstd::byte_buffer<N> &contents) const
    {
        auto page = dynamic_new<file_page>();

        if (!page)
        {
            return VolumeResultCode::FAILED;
        }

        const OpenResult file = OpenFile(path);

        if (!file)
        {
            return file.error();
        }

        VolumeResultCode result = VolumeResultCode::SUCCESS;

        contents.clear();

        while (contents.length() < N)
        {
            const minstd::byte_region room = minstd::byte_region(*page).subregion(0, N - contents.length());
            const CountResult count = ReadOpenFile(*file, contents.length(), room);

            if (!count || (*count == 0))
            {
                result = count.result_code();
                break;
            }

            contents.append(minstd::byte_view(*page).first(*count));
        }

        CloseFile(*file);

        return result;
    }

    //  An empty file, unless there is one of that name already.

    VolumeResultCode CreateFile(minstd::string_view path) const;

    VolumeResultCode CreateDirectory(minstd::string_view path) const;
    VolumeResultCode DeleteFile(minstd::string_view path) const;
    VolumeResultCode DeleteDirectory(minstd::string_view path) const;

    //  The new name is only a name: what is renamed stays in its directory.

    VolumeResultCode RenameFile(minstd::string_view path, minstd::string_view new_name) const;
    VolumeResultCode RenameDirectory(minstd::string_view path, minstd::string_view new_name) const;

private:
    using CountResult = minstd::value_result<VolumeResultCode, size_t>;
    using OpenResult = minstd::value_result<VolumeResultCode, uint64_t>;

    uint32_t number_;

    CountResult ReadEntries(minstd::string_view path, uint64_t first, entry_page &page) const;
    VolumeResultCode Change(uint32_t operation, minstd::string_view path, minstd::string_view new_name = {}) const;

    OpenResult OpenFile(minstd::string_view path) const;
    static CountResult ReadOpenFile(uint64_t handle, uint64_t offset, minstd::byte_region into);
    static void CloseFile(uint64_t handle);

    static VolumeEntry EntryOf(const FilesystemEntry &entry);
};
