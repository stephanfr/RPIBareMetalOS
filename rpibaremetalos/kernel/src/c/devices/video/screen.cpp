// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/video/screen.h"

#include <algorithm>
#include <bytes>
#include <optional>

#include "devices/character_io.h"
#include "devices/video/video_text_ring.h"
#include "heaps.h"
#include "os_entity.h"
#include "synchronization.h"
#include "task/channels.h"
#include "task/task_impl.h"
#include "uapi/video.h"

namespace
{
    //  Writers, ISRs among them, never wait for the driver: they add to the channel's ring, and signal it.

    class ScreenProxy : public CharacterIODevice
    {
    public:
        ScreenProxy()
            : CharacterIODevice(true, "screen", "HDMI")
        {
        }

        void putc(unsigned int c) override
        {
            const char text = static_cast<char>(c);

            Write(&text, 1);
        }

        void Write(const char *text, size_t length) override
        {
            for (size_t start = 0; start < length; start += VIDEO_TEXT_WRITE_MAX)
            {
                InterruptLockGuard guard(lock_);

                Append(minstd::string_view(text + start, minstd::min<size_t>(length - start, VIDEO_TEXT_WRITE_MAX)));
            }

            //  Without a driver there may be no scheduler yet either, which a signal needs.  One that opens the channel just now
            //      reads the text before it first receives.

            __atomic_thread_fence(__ATOMIC_SEQ_CST);

            if (GetChannel(ChannelId::VIDEO).Server() != 0)
            {
                GetChannel(ChannelId::VIDEO).Signal();
            }
        }

        //  There is no input.

        unsigned int getc() override
        {
            for (;;)
            {
                task::Task::GetTask().SleepFor(minstd::chrono::milliseconds(1000));
            }
        }

    private:
        static constexpr size_t EARLY_TEXT_SIZE = 4096;

        SpinLock lock_;

        //  Under lock_

        minstd::byte_buffer<EARLY_TEXT_SIZE> early_text_;       //  until the channels have memory
        minstd::optional<VideoTextRing> ring_;

        void Append(minstd::string_view text)
        {
            if (!ring_.has_value())
            {
                uint8_t *memory = GetChannel(ChannelId::VIDEO).Memory();

                if (memory == nullptr)
                {
                    early_text_.append(minstd::byte_view(reinterpret_cast<const uint8_t *>(text.data()), text.length()));
                    return;
                }

                ring_.emplace(memory + CHANNEL_DATA_OFFSET);
                ring_->Append(minstd::string_view(reinterpret_cast<const char *>(early_text_.view().data()), early_text_.view().length()));
            }

            ring_->Append(text);
        }
    };

    VideoFrameBuffer framebuffer;
}

void RegisterScreen()
{
    if (!framebuffer.Allocate())
    {
        return;
    }

    auto screen = make_static_unique<ScreenProxy>();

    GetOSEntityRegistry().AddEntity(screen);
}

VideoFrameBuffer &GetVideoFrameBuffer()
{
    return framebuffer;
}

bool ScreenPresent()
{
    return framebuffer.IsAllocated();
}

unsigned long VideoDriverArgument()
{
    return VIDEO_ARGUMENT(framebuffer.Width(), framebuffer.Height(), framebuffer.Pitch(), framebuffer.BytesPerPixel());
}
