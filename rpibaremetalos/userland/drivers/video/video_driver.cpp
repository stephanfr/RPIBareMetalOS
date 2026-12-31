// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The screen's driver: draws the console's text, which the kernel leaves in the video channel (video.h), on the framebuffer that
//      the kernel got from the firmware at boot.
//
//  Nothing is passed on in a swap: a new driver reads the text again, and draws it over what the old one drew.

#include "framebuffer.h"
#include "screen_text.h"
#include "start_information.h"
#include "system_calls.h"
#include "text_reader.h"
#include "video.h"

namespace
{
    //  Between two paintings, so that a stream of output is drawn a screen at a time and not a line at a time.

    constexpr uint64_t FRAME_TIME_US = 20000;

    //  4096x2304.  A larger screen is used in part.

    constexpr uint32_t MAX_COLUMNS = 512;
    constexpr uint32_t MAX_ROWS = 288;

    using Text = ScreenText<MAX_COLUMNS, MAX_ROWS>;

    //  A receive that only looks: 0 would wait for good.

    constexpr uint64_t LOOK_US = 1;

    //  Keeps what is on the screen, so that only what changed is drawn.

    class Painter
    {
    public:
        Painter(Framebuffer &framebuffer, const Text &text)
            : framebuffer_(framebuffer),
              text_(text)
        {
        }

        void Begin()
        {
            next_row_ = 0;
        }

        //  Draws the next row that has changed.  False when there is none left since Begin().

        bool PaintRow()
        {
            while (next_row_ < text_.Rows())
            {
                if (Paint(next_row_++))
                {
                    Framebuffer::Finish();
                    return true;
                }
            }

            return false;
        }

    private:
        static constexpr uint8_t DRAWN = 0x80;

        Framebuffer &framebuffer_;
        const Text &text_;

        uint32_t next_row_ = 0;
        uint8_t painted_[MAX_ROWS][MAX_COLUMNS] = {};       //  a character with DRAWN, or 0

        bool Paint(uint32_t row)
        {
            bool changed = false;

            for (uint32_t column = 0; column < text_.Columns(); column++)
            {
                const char c = text_.At(column, row);
                const uint8_t cell = static_cast<uint8_t>(c) | DRAWN;

                if (painted_[row][column] != cell)
                {
                    framebuffer_.DrawCharacter(column, row, c);
                    painted_[row][column] = cell;
                    changed = true;
                }
            }

            return changed;
        }
    };
}

extern "C" int main(const StartInformation *start)
{
    uint32_t device;
    uint32_t channel;
    uint64_t pixels;
    uint64_t page;
    uint64_t data_size;

    if (sc_ProgramTakeOver() != PROGRAM_SUCCESS)
    {
        return 1;
    }

    if (sc_DeviceOpen(DEVICE_NAME_FRAMEBUFFER, &device, &pixels) != DEVICE_SUCCESS)
    {
        return 1;
    }

    if ((sc_ChannelOpen(CHANNEL_NAME_VIDEO, &channel, &page, &data_size) != CHANNEL_SUCCESS) || (data_size < VIDEO_DATA_SIZE))
    {
        return 1;
    }

    Framebuffer framebuffer(pixels, start->argument_);

    if (!framebuffer.Usable())
    {
        sc_Write("video: the framebuffer's shape makes no sense\n");
        return 1;
    }

    //  Static, as they are too big for the stack to be a good place.

    static Text text(framebuffer.Columns(), framebuffer.Rows());
    static Painter painter(framebuffer, text);

    TextReader reader(reinterpret_cast<const volatile uint8_t *>(page + CHANNEL_DATA_OFFSET));

    framebuffer.ClearOutside(text.Columns(), text.Rows());

    //  One row at a time, yielding after each, as a woken driver on this core may have only a FIFO's worth of time.  On a busy core a
    //      yield can take a tick, and a swap waits only so long for this driver, so the channel is looked at in between.

    bool painting = false;
    bool text_waits = true;

    for (;;)
    {
        if (!painting && text_waits)
        {
            reader.ReadTo(text);
            painter.Begin();
            painting = true;
            text_waits = false;
        }

        if (painting)
        {
            painting = painter.PaintRow();

            if (painting)
            {
                sc_Yield();
            }
            else
            {
                sc_Sleep(FRAME_TIME_US);
            }
        }

        const int received = sc_ChannelReceive(channel, (painting || text_waits) ? LOOK_US : CHANNEL_WAIT_FOREVER, 0);

        if (received >= 0)
        {
            sc_ChannelReply(channel, 0, 0);
        }
        else if (received == CHANNEL_EVENT)
        {
            text_waits = true;
        }
        else if (received == CHANNEL_QUIESCE)
        {
            sc_ProgramHandOver();
        }
        else if (received != CHANNEL_TIMED_OUT)
        {
            return 1;
        }
    }
}
