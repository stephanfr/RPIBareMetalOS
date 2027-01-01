// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The framebuffer, as the firmware allocates it at boot.  The kernel draws nothing on it: its first screen is a device of the
//      screen's driver (devices/user_devices.h).

class VideoFrameBuffer
{
public:
    VideoFrameBuffer() = default;

    VideoFrameBuffer(const VideoFrameBuffer &) = delete;
    VideoFrameBuffer &operator=(const VideoFrameBuffer &) = delete;

    //  Asks the firmware for whatever physical resolution it already
    //      negotiated with the monitor over EDID, then requests a
    //      matching framebuffer at 32bpp (see SetColourDepthTag's comment
    //      in gpu_mailbox_messages.h for why 32 rather than anything
    //      else). Falls back to a resolution effectively every HDMI
    //      monitor supports if that query fails.  The firmware may apply
    //      less than 32bpp (RPi5 returns 16bpp RGB even when 32bpp is requested).
    //
    //  Returns false, leaving the framebuffer unallocated, on any mailbox
    //      failure or a zero/nonsensical response. This is an ordinary,
    //      expected outcome (no monitor attached, running under QEMU with
    //      no display).
    //
    //  Only before stage-2 is on: EL2 refuses it afterwards.  The memory is black, and holds nothing the firmware left there.

    bool Allocate();

    bool IsAllocated() const
    {
        return size_in_bytes_ != 0;
    }

    //  All of it, or 0 and 0.  EL2 keeps it mapped when it takes the VideoCore's memory away from the kernel.

    uint64_t PhysicalBase() const { return physical_base_; }
    uint64_t SizeInBytes() const { return size_in_bytes_; }

    //  The pages that the first screen is in.

    uint64_t ScreenPagesInBytes() const
    {
        return ((static_cast<uint64_t>(pitch_) * height_) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    }

    uint32_t Width() const { return width_; }
    uint32_t Height() const { return height_; }
    uint32_t Pitch() const { return pitch_; }
    uint32_t BytesPerPixel() const { return bytes_per_pixel_; }

    //  Double buffering: up to MAX_BUFFERS screens, stacked in one allocation, of which the display scans out the Show buffer,
    //      at first 0.  Show changes the virtual offset, which needs no reallocation, so it works through EL2 once stage-2 is
    //      on.  Not locked.

    static constexpr uint32_t MAX_BUFFERS = 2;

    uint32_t BufferCount() const { return buffer_count_; }
    uint32_t ShownBuffer() const { return shown_buffer_; }

    bool Show(uint32_t buffer);

private:
    static constexpr uint32_t REQUESTED_DEPTH_BITS_PER_PIXEL = 32;
    static constexpr uint32_t DEFAULT_FALLBACK_WIDTH = 1024;
    static constexpr uint32_t DEFAULT_FALLBACK_HEIGHT = 768;
    static constexpr uint64_t PAGE_SIZE = 4096;

    uint64_t physical_base_ = 0;
    uint64_t size_in_bytes_ = 0;
    uint32_t pitch_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t bytes_per_pixel_ = 0;
    uint32_t buffer_count_ = 0;
    uint32_t shown_buffer_ = 0;

    bool AllocateBuffers(uint32_t requested_width, uint32_t requested_height, uint32_t buffers);
};
