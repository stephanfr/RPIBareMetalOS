// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/video/console_video_framebuffer.h"

#include <chrono>

#include "devices/video/fonts/basic_8x8.h"
#include "heaps.h"
#include "task/tasks.h"

namespace
{
    //  Between two paintings, so that a stream of output is drawn a screen at a time and not a line at a time.

    constexpr minstd::chrono::milliseconds FRAME_TIME(20);

    constexpr size_t WRITE_CHUNK = 128;     //  the most characters taken with interrupts off
}

ConsoleVideoFrameBuffer::ConsoleVideoFrameBuffer(const char *alias, uint32_t foreground_color, uint32_t background_color)
    : CharacterIODevice(true, "ConsoleVideoFrameBuffer", alias),
      VideoFrameBuffer(),
      allocated_(Allocate()),
      text_(__os_static_heap_resource, allocated_ ? Width() / CELL_WIDTH : 0, allocated_ ? Height() / CELL_HEIGHT : 0),
      painted_(__os_static_heap_resource, static_cast<size_t>(text_.Columns()) * text_.Rows()),
      row_(__os_static_heap_resource, text_.Columns()),
      foreground_color_(foreground_color),
      background_color_(background_color)
{
    if (allocated_)
    {
        for (uint32_t buffer = BufferCount(); buffer-- > 0;)
        {
            DrawTo(buffer);
            Clear(background_color_);
        }

        memset(painted_.data(), ' ', painted_.buffer_size());
    }

    //  NOTE: if Allocate() failed here, this object is constructed but
    //      IsAllocated() is false -- putc() below is a no-op in that
    //      state. Callers must check IsAllocated() before registering
    //      this device with GetOSEntityRegistry(); this constructor does
    //      not park the core or throw the way a hard dependency would.
}

void ConsoleVideoFrameBuffer::putc(unsigned int c)
{
    const char text = static_cast<char>(c);

    Write(&text, 1);
}

void ConsoleVideoFrameBuffer::Write(const char *text, size_t length)
{
    if (!IsAllocated())
    {
        return;
    }

    bool line_ended = false;

    for (size_t start = 0; start < length; start += WRITE_CHUNK)
    {
        InterruptLockGuard guard(lock_);

        for (size_t i = start; (i < length) && (i < start + WRITE_CHUNK); i++)
        {
            text_.Put(text[i]);
            line_ended |= (text[i] == '\n');
        }
    }

    Changed(line_ended);
}

void ConsoleVideoFrameBuffer::Changed(bool line_ended)
{
    if (painting_.load(minstd::memory_order_acquire))
    {
        changed_.Ring();
        return;
    }

    if (!line_ended)
    {
        return;
    }

    InterruptLockGuard guard(early_lock_);

    for (uint32_t row = 0; row < text_.Rows(); row++)
    {
        PaintRow(row);
    }
}

bool ConsoleVideoFrameBuffer::StartPainting()
{
    painting_.store(true, minstd::memory_order_release);
    changed_.Ring();

    if (task::GetTaskManager().ForkKernelTask(&painter_, task::TaskDefinition{"screen"}).Failed())
    {
        painting_.store(false, minstd::memory_order_release);
        return false;
    }

    return true;
}

//  Yields after each row it draws, as a woken task on this core, such as the console's driver, may have only a FIFO's worth of
//      time.

void ConsoleVideoFrameBuffer::Painter::Run()
{
    for (;;)
    {
        screen_.changed_.Wait(task::WaitReason::EVENT);

        for (uint32_t row = 0; row < screen_.text_.Rows(); row++)
        {
            if (screen_.PaintRow(row))
            {
                Yield();
            }
        }

        task::Task::GetTask().SleepFor(FRAME_TIME);
    }
}

bool ConsoleVideoFrameBuffer::PaintRow(uint32_t row)
{
    const uint32_t columns = text_.Columns();

    {
        InterruptLockGuard guard(lock_);

        memcpy(row_.data(), text_.Row(row).data(), columns);
    }

    char *painted = painted_.data() + static_cast<size_t>(row) * columns;
    uint32_t first = columns;
    uint32_t last = 0;

    for (uint32_t column = 0; column < columns; column++)
    {
        const char c = row_.data()[column];

        if (c != painted[column])
        {
            DrawGlyph(column, row, c);
            painted[column] = c;

            first = minstd::min(first, column);
            last = column;
        }
    }

    if (first == columns)
    {
        return false;
    }

    FlushRect(first * CELL_WIDTH, row * CELL_HEIGHT, (last - first + 1) * CELL_WIDTH, CELL_HEIGHT);

    return true;
}

//  Straight to the pixels, for speed, and not flushed: each flush ends in a full 'dsb sy'.

void ConsoleVideoFrameBuffer::DrawGlyph(uint32_t column, uint32_t row, char c)
{
    const unsigned char *glyph = font8x8_basic[static_cast<uint8_t>(c)];

    const uint32_t origin_x = column * CELL_WIDTH;
    const uint32_t origin_y = row * CELL_HEIGHT;

    const uint32_t foreground = NativePixel(foreground_color_);
    const uint32_t background = NativePixel(background_color_);

    for (uint32_t line = 0; line < GLYPH_HEIGHT; line++)
    {
        const unsigned char bits = glyph[line];

        for (uint32_t scale_y = 0; scale_y < GLYPH_SCALE; scale_y++)
        {
            volatile uint8_t *dest_row = RowAt(origin_y + (line * GLYPH_SCALE) + scale_y);

            for (uint32_t col = 0; col < GLYPH_WIDTH; col++)
            {
                const uint32_t native = (bits & (1u << col)) ? foreground : background;

                for (uint32_t scale_x = 0; scale_x < GLYPH_SCALE; scale_x++)
                {
                    WritePixel(dest_row, origin_x + (col * GLYPH_SCALE) + scale_x, native);
                }
            }
        }
    }
}

unsigned int ConsoleVideoFrameBuffer::getc(void)
{
    for (;;)
    {
        asm volatile("wfe");
    }
}
