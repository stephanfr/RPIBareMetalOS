// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <bytes>
#include <fixed_string>
#include <result>
#include <string_view>

#include "os_config.h"

typedef enum class BootFileResultCode : uint32_t
{
    SUCCESS = 0,
    NOT_FOUND,
    UNREADABLE,
} BootFileResultCode;

minstd::string_view ToString(BootFileResultCode code);

//  A file on the boot partition, open for reading through the filesystem service (uapi/filesystem.h) until it is destroyed.
//      Every call may wait for the service, and for its successor when it restarts, which a reader doesn't notice.  So not
//      for the program manager's task, which restarts it, nor where the caller can't block.
//
//      auto file = BootFile::Open("drivers/usb.drv");
//      if (file) { auto length = file->Read(0, minstd::byte_region(block)); ... }

class BootFile
{
private:
    using path_string = minstd::fixed_string<MAX_FILENAME_LENGTH + 1>;

public:
    using OpenResult = minstd::value_result<BootFileResultCode, BootFile>;
    using ReadResult = minstd::value_result<BootFileResultCode, size_t>;

    //  A path without a leading '/' starts at the root.

    static OpenResult Open(minstd::string_view path);

    BootFile(BootFile &&other);
    ~BootFile();

    BootFile(const BootFile &) = delete;
    BootFile &operator=(const BootFile &) = delete;
    BootFile &operator=(BootFile &&) = delete;

    uint64_t Size() const
    {
        return size_;
    }

    //  Fills the region with the bytes from 'offset' on.  The length read is less only at the file's end.

    ReadResult Read(uint64_t offset, minstd::byte_region destination);

private:
    static constexpr uint64_t NOT_OPEN = 0;

    path_string path_;
    uint64_t handle_ = NOT_OPEN;
    uint64_t size_ = 0;

    explicit BootFile(const path_string &path)
        : path_(path)
    {
    }

    BootFileResultCode OpenHandle();
};

//  The file in 'folder' whose name ends in 'extension' and comes first after 'previous', in the order of their bytes: an empty one for the first.
//      NOT_FOUND after the last.  In lower case, as a volume may list a short name in capitals, and finds a file by either.  It holds no more than that name, so a long folder is listed once for each of its files.  Waits as BootFile does.

using boot_file_name = minstd::fixed_string<MAX_FILENAME_LENGTH>;
using BootFileNameResult = minstd::value_result<BootFileResultCode, boot_file_name>;

BootFileNameResult NextBootFile(minstd::string_view folder, minstd::string_view extension, minstd::string_view previous);
