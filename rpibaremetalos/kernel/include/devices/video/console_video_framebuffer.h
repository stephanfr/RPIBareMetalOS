// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <synchronization.h>

#include <atomic>
#include <buffer>

#include "devices/character_io.h"
#include "devices/video/screen_text.h"
#include "devices/video/video_framebuffer.h"
#include "task/io_doorbell.h"
#include "task/runnable.h"

//
//  Text console rendered onto a VideoFrameBuffer using an 8x8 bitmap font.
//      This is also a CharacterIODevice like UART0/UART1, so it can be registered with
//      GetOSEntityRegistry() and used anywhere a CharacterIODevice is
//      expected -- but unlike them, allocation can legitimately fail (no
//      monitor attached, running under QEMU with no display), so callers
//      MUST check IsAllocated() before registering/using this device,
//      rather than treating construction failure as fatal the way
//      SetupSerialConsole() does for UART0/UART1.
//
//  Drawing takes milliseconds, so writers, ISRs among them, only change the text, and a task draws what changed with interrupts
//      on.  Until StartPainting(), each line is drawn as it ends.
//
//  getc() has no real input source -- this device is output-only. It blocks
//      forever rather than returning, so it is only ever reachable in the
//      framebuffer-only fallback (RPi5 with the RP1 UART unavailable), where
//      there is no input device to read from in the first place.

class ConsoleVideoFrameBuffer : public CharacterIODevice, public VideoFrameBuffer
{
private:
    class Painter : public Runnable
    {
    public:
        explicit Painter(ConsoleVideoFrameBuffer &screen)
            : screen_(screen)
        {
        }

        void Run() override;

    private:
        ConsoleVideoFrameBuffer &screen_;
    };

public:
    ConsoleVideoFrameBuffer(const char *alias, uint32_t foreground_color, uint32_t background_color);

    virtual ~ConsoleVideoFrameBuffer() {}

    void putc(unsigned int c) override;
    void Write(const char *text, size_t length) override;
    unsigned int getc(void) override;

    //  Forks the task that draws.  Once, after the task manager starts.

    bool StartPainting();

private:
    static constexpr uint32_t GLYPH_WIDTH = 8;
    static constexpr uint32_t GLYPH_HEIGHT = 8;
    static constexpr uint32_t GLYPH_SCALE = 1;
    static constexpr uint32_t CELL_WIDTH = GLYPH_WIDTH * GLYPH_SCALE;
    static constexpr uint32_t CELL_HEIGHT = GLYPH_HEIGHT * GLYPH_SCALE;

    const bool allocated_;                  //  before text_, whose size it decides

    SpinLock lock_;
    ScreenText text_;                       //  under lock_

    //  The painter's, or before there is one, whoever holds early_lock_.

    SpinLock early_lock_;
    minstd::heap_buffer<char> painted_;     //  what the screen shows, row by row
    minstd::heap_buffer<char> row_;

    task::IODoorbell changed_;
    minstd::atomic<bool> painting_{false};
    Painter painter_{*this};

    const uint32_t foreground_color_;
    const uint32_t background_color_;

    void Changed(bool line_ended);

    //  True if the row had changed.

    bool PaintRow(uint32_t row);

    void DrawGlyph(uint32_t column, uint32_t row, char c);
};
