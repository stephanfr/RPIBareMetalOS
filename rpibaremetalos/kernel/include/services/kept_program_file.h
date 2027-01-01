// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <bytes>
#include <memory>

#include "platform/memory_model.h"

//  A program's file in memory: in a frame block this owns, or in the boot bundle, which stays for good.

class KeptProgramFile
{
public:
    explicit KeptProgramFile(minstd::byte_view in_bundle)
        : bytes_(in_bundle)
    {
    }

    //  'frame' is 'frame_size' bytes from MemoryModel::AllocateUserFrame(), and the file its first 'length'.

    KeptProgramFile(MemoryPagePointer frame, uint64_t frame_size, size_t length)
        : frame_(frame),
          frame_size_(frame_size),
          bytes_(static_cast<const uint8_t *>(static_cast<uint8_t *>(frame)), length)
    {
    }

    ~KeptProgramFile()
    {
        if (frame_size_ != 0)
        {
            MemoryModel::ReleaseUserFrame(frame_, frame_size_);
        }
    }

    KeptProgramFile(const KeptProgramFile &) = delete;
    KeptProgramFile &operator=(const KeptProgramFile &) = delete;

    minstd::byte_view bytes() const
    {
        return bytes_;
    }

private:
    MemoryPagePointer frame_{0};
    uint64_t frame_size_ = 0;
    minstd::byte_view bytes_;
};

using KeptProgramFilePointer = minstd::unique_ptr<KeptProgramFile>;
