// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The video channel, between the kernel and the driver that draws the console's text on the screen.  Part of the user ABI
//      (include/uapi).
//
//  The channel's data area holds a ring of the latest text.  The kernel writes characters, then advances the head, with
//      release ordering.  The head is a count of all the characters there have been, and a character's place is its count
//      modulo VIDEO_TEXT_RING_SIZE.  The kernel signals the channel when it adds some.
//
//  The kernel never waits: the driver keeps count of what it has read, and one that falls too far behind loses the oldest.  A new
//      driver reads from the oldest on, so the screen comes back as it was, or as much of it as the ring holds.
//
//  Past the head, over the oldest, the kernel may be writing up to VIDEO_TEXT_WRITE_MAX characters, so only the
//      VIDEO_TEXT_KEPT before the head can be relied on.  The driver reads the head again after copying some: if they are
//      no longer among those, what it copied may be torn.
//
//  There are no requests: the driver replies to any with no data.

#include <stdint.h>

#include "channels.h"

#define CHANNEL_NAME_VIDEO          "video"

//  Offsets in the data area.

#define VIDEO_TEXT_HEAD_OFFSET      0x0000          /* a uint64_t */
#define VIDEO_TEXT_RING_OFFSET      0x1000
#define VIDEO_TEXT_RING_SIZE        0x10000         /* a power of two */

#define VIDEO_TEXT_WRITE_MAX        128
#define VIDEO_TEXT_KEPT             (VIDEO_TEXT_RING_SIZE - VIDEO_TEXT_WRITE_MAX)

#define VIDEO_DATA_SIZE             (VIDEO_TEXT_RING_OFFSET + VIDEO_TEXT_RING_SIZE)

//  The driver's argument, the framebuffer's shape: width and height in pixels, and the bytes from a row to the next.  A pixel is
//      2 bytes (RGB565) or 4 (0x00RRGGBB).

#define VIDEO_ARGUMENT(width, height, pitch, bytes_per_pixel) \
    ((uint64_t)(width) | ((uint64_t)(height) << 16) | ((uint64_t)(pitch) << 32) | ((uint64_t)(bytes_per_pixel) << 56))

#define VIDEO_WIDTH(argument)           ((uint32_t)((argument) & 0xFFFF))
#define VIDEO_HEIGHT(argument)          ((uint32_t)(((argument) >> 16) & 0xFFFF))
#define VIDEO_PITCH(argument)           ((uint32_t)(((argument) >> 32) & 0xFFFFFF))
#define VIDEO_BYTES_PER_PIXEL(argument) ((uint32_t)((argument) >> 56))
