// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <string_view>

#include "uapi/video.h"

//  The kernel's side of the video channel's ring of text (uapi/video.h), which never waits for the driver.  Not locked.

class VideoTextRing
{
public:
    explicit VideoTextRing(uint8_t *data_area)
        : head_index_(reinterpret_cast<uint64_t *>(data_area + VIDEO_TEXT_HEAD_OFFSET)),
          ring_(data_area + VIDEO_TEXT_RING_OFFSET)
    {
    }

    void Append(minstd::string_view text)
    {
        for (size_t start = 0; start < text.length(); start += VIDEO_TEXT_WRITE_MAX)
        {
            Publish(text.substr(start, VIDEO_TEXT_WRITE_MAX));
        }
    }

private:
    uint64_t *const head_index_;
    uint8_t *const ring_;

    uint64_t head_ = 0;                     //  the driver can rewrite the shared copy, so not that

    void Publish(minstd::string_view text)
    {
        //  The last head is seen before what is written over the oldest text.

        __atomic_thread_fence(__ATOMIC_RELEASE);

        for (size_t i = 0; i < text.length(); i++)
        {
            __atomic_store_n(&ring_[(head_ + i) % VIDEO_TEXT_RING_SIZE], static_cast<uint8_t>(text[i]), __ATOMIC_RELAXED);
        }

        head_ += text.length();
        __atomic_store_n(head_index_, head_, __ATOMIC_RELEASE);
    }
};
