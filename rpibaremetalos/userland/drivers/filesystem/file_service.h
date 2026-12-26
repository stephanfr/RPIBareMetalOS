// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <fixed_string>
#include <memory>
#include <optional>
#include <string_view>

#include "filesystem/fat32_filesystem.h"
#include "filesystem/filesystems.h"

#include "filesystem.h"
#include "handle_table.h"
#include "sd_card_device.h"

//  The filesystem channel's requests, on the volumes it mounts.  'data', FILESYSTEM_DATA_SIZE bytes, holds what comes with a
//      request and what goes with its reply.

class FileService
{
private:
    static constexpr size_t MAX_OPEN_FILES = 128;
    static constexpr size_t MAX_OPEN_FILES_PER_CLIENT = 32;

    struct OpenFile
    {
        minstd::unique_ptr<filesystems::File> file_;
        uint64_t size_ = 0;
        uint64_t position_ = 0;
        bool writable_ = false;
    };

    using Volume = minstd::reference_wrapper<filesystems::fat32::FAT32Filesystem>;

public:
    FileService(SdCardDevice &card, uint32_t instance, uint8_t *data)
        : card_(card),
          data_(data),
          files_(instance)
    {
    }

    //  False if the card has no volume to serve.

    bool Mount();

    //  'data_length' bytes came with the request.

    FilesystemReply Serve(uint32_t client, const FilesystemRequest &request, uint64_t data_length);

    void ClientExited(uint32_t client)
    {
        files_.RemoveAllOf(client);
    }

private:
    SdCardDevice &card_;
    uint8_t *const data_;

    minstd::optional<Volume> volumes_[MAX_PARTITIONS_ON_MASS_STORAGE_DEVICE];
    uint32_t volume_count_ = 0;

    HandleTable<OpenFile, MAX_OPEN_FILES, MAX_OPEN_FILES_PER_CLIENT> files_;

    FilesystemReply NameVolume(filesystems::fat32::FAT32Filesystem &volume);
    FilesystemReply Open(uint32_t client, filesystems::fat32::FAT32Filesystem &volume, minstd::string_view path, uint32_t flags);
    FilesystemReply Change(uint32_t operation, filesystems::fat32::FAT32Filesystem &volume, minstd::string_view path, minstd::string_view new_name);
    FilesystemReply List(filesystems::fat32::FAT32Filesystem &volume, minstd::string_view path, uint64_t first);
    FilesystemReply Read(uint32_t client, const FilesystemRequest &request);
    FilesystemReply Write(uint32_t client, const FilesystemRequest &request, uint64_t data_length);
    FilesystemReply Close(uint32_t client, uint64_t handle);
};
