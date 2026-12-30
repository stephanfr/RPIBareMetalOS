// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "platform/memory_manager.h"

//  Bytes in whole pages of their own, for a big buffer that is taken often.  Released, they can be used again at once and for any
//      size, while the kernel's heap never merges freed blocks and holds back over a hundred on each core before it reuses one.
//      Not cleared.
//
//      const PageBuffer buffer(length);
//      if (buffer.Allocated()) { memcpy(buffer.Data(), source, buffer.Length()); }

class PageBuffer
{
public:
    explicit PageBuffer(size_t length)
        : length_(length),
          pages_((length == 0) ? MemoryPagePointer{0} : GetMemoryManager().GetFreeBlock(length))
    {
    }

    ~PageBuffer()
    {
        if (Allocated())
        {
            GetMemoryManager().ReleaseBlock(pages_, length_);
        }
    }

    PageBuffer(const PageBuffer &) = delete;
    PageBuffer &operator=(const PageBuffer &) = delete;

    bool Allocated() const
    {
        return pages_.Physical() != 0;
    }

    size_t Length() const
    {
        return length_;
    }

    //  For what takes a pointer: the copies to and from user memory, and a device's calls.  Null unless allocated.

    uint8_t *Data() const
    {
        return Allocated() ? static_cast<uint8_t *>(pages_) : nullptr;
    }

private:
    const size_t length_;
    const MemoryPagePointer pages_;
};
