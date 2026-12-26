// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <bytes>

#include "uapi/filesystem.h"

//  The kernel's calls to the filesystem service (uapi/filesystem.h), for BootFile and CardVolume, which the rest of the kernel
//      uses.  They wait, so not from the driver manager's task, which restarts the service, nor where the caller can't block.

struct FilesystemAnswer
{
    int channel_ = CHANNEL_NO_SERVER;
    FilesystemReply reply_ = {};
    size_t data_length_ = 0;

    bool Gave(int32_t result) const
    {
        return (channel_ == CHANNEL_SUCCESS) && (reply_.result == result);
    }
};

//  Made again if a restart of the service cuts it short.  A reply's data goes to 'data'.

FilesystemAnswer AskFilesystem(const FilesystemRequest &request, minstd::byte_region data = {});

//  For a change, which the service may have made before it exited: made again only if it never reached the service.

FilesystemAnswer ChangeFilesystem(const FilesystemRequest &request);
