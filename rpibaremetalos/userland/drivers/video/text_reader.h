// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "video.h"

//  Reads the channel's ring of text (video.h), from the oldest that is there.  After a loss it goes on at the next line.

class TextReader
{
public:
    explicit TextReader(const volatile uint8_t *data)
        : head_(reinterpret_cast<const volatile uint64_t *>(data + VIDEO_TEXT_HEAD_OFFSET)),
          ring_(data + VIDEO_TEXT_RING_OFFSET)
    {
    }

    //  What there is as this is called, so that it ends however fast more comes.

    template <typename Screen>
    void ReadTo(Screen &screen)
    {
        const uint64_t end = Head();

        SkipLost(end);

        while (next_ < end)
        {
            char chunk[CHUNK];
            const uint64_t left = end - next_;
            const uint32_t count = (left < CHUNK) ? static_cast<uint32_t>(left) : CHUNK;

            for (uint32_t i = 0; i < count; i++)
            {
                chunk[i] = static_cast<char>(ring_[(next_ + i) % VIDEO_TEXT_RING_SIZE]);
            }

            //  With the kernel's fence: if a character read was new, so is the head.

            __atomic_thread_fence(__ATOMIC_ACQUIRE);

            if (SkipLost(Head()))
            {
                continue;
            }

            next_ += count;

            for (uint32_t i = 0; i < count; i++)
            {
                Put(screen, chunk[i]);
            }
        }
    }

private:
    static constexpr uint32_t CHUNK = 256;

    const volatile uint64_t *const head_;
    const volatile uint8_t *const ring_;

    uint64_t next_ = 0;
    bool mid_line_ = false;

    uint64_t Head() const
    {
        return __atomic_load_n(head_, __ATOMIC_ACQUIRE);
    }

    bool SkipLost(uint64_t head)
    {
        if ((head <= VIDEO_TEXT_KEPT) || (next_ >= head - VIDEO_TEXT_KEPT))
        {
            return false;
        }

        next_ = head - VIDEO_TEXT_KEPT;
        mid_line_ = true;

        return true;
    }

    template <typename Screen>
    void Put(Screen &screen, char c)
    {
        mid_line_ = mid_line_ && (c != '\n');

        if (!mid_line_)
        {
            screen.Put(c);
        }
    }
};
