// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The screen driver's drawing is pure in the user tree; it compiles here as it is.

#include "../../userland/drivers/video/framebuffer.cpp"

namespace
{
    constexpr uint32_t WIDTH = 28;          //  three cells and a margin of 4
    constexpr uint32_t HEIGHT = 18;         //  two cells and a margin of 2
    constexpr uint32_t PADDING = 4;         //  pixels between the end of a row and the next

    constexpr uint32_t GREEN_32 = 0x0000FF00;
    constexpr uint16_t GREEN_16 = 0x07E0;

    //  Marked, so that whatever is drawn shows, black included.

    template <typename Pixel>
    class Pixels
    {
    public:
        static constexpr Pixel MARK = static_cast<Pixel>(0xAAAAAAAA);

        Pixels()
        {
            for (Pixel &pixel : pixels_)
            {
                pixel = MARK;
            }
        }

        uint64_t Address() const
        {
            return reinterpret_cast<uint64_t>(pixels_);
        }

        uint64_t Argument() const
        {
            return VIDEO_ARGUMENT(WIDTH, HEIGHT, STRIDE * sizeof(Pixel), sizeof(Pixel));
        }

        Pixel At(uint32_t x, uint32_t y) const
        {
            return pixels_[(y * STRIDE) + x];
        }

        static constexpr uint32_t STRIDE = WIDTH + PADDING;

    private:
        Pixel pixels_[STRIDE * HEIGHT];
    };

    template <typename Pixel>
    void CheckCharacter(Pixel foreground)
    {
        Pixels<Pixel> pixels;
        Framebuffer framebuffer(pixels.Address(), pixels.Argument());

        CHECK_TRUE(framebuffer.Usable());

        framebuffer.DrawCharacter(1, 1, '!');       //  0x18, 0x3C, 0x3C, 0x18, 0x18, 0, 0x18, 0

        const uint8_t glyph[] = {0x18, 0x3C, 0x3C, 0x18, 0x18, 0x00, 0x18, 0x00};

        for (uint32_t y = 0; y < HEIGHT; y++)
        {
            for (uint32_t x = 0; x < Pixels<Pixel>::STRIDE; x++)
            {
                const bool inside = (x >= 8) && (x < 16) && (y >= 8) && (y < 16);
                const bool lit = inside && ((glyph[y - 8] & (1u << (x - 8))) != 0);
                const Pixel expected = lit ? foreground : (inside ? static_cast<Pixel>(0) : Pixels<Pixel>::MARK);

                CHECK_EQUAL(static_cast<uint32_t>(expected), static_cast<uint32_t>(pixels.At(x, y)));
            }
        }
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(VideoFramebufferTests)
    {};
#pragma GCC diagnostic pop

    TEST(VideoFramebufferTests, TheArgumentHoldsTheShape)
    {
        const uint64_t argument = VIDEO_ARGUMENT(3840, 2160, 15360, 4);

        CHECK_EQUAL(3840U, VIDEO_WIDTH(argument));
        CHECK_EQUAL(2160U, VIDEO_HEIGHT(argument));
        CHECK_EQUAL(15360U, VIDEO_PITCH(argument));
        CHECK_EQUAL(4U, VIDEO_BYTES_PER_PIXEL(argument));
    }

    TEST(VideoFramebufferTests, ACharacterIsDrawnInItsCellAndNowhereElse)
    {
        CheckCharacter<uint32_t>(GREEN_32);
        CheckCharacter<uint16_t>(GREEN_16);
    }

    TEST(VideoFramebufferTests, ClearingOutsideLeavesTheTextAndTheEndOfEachRow)
    {
        Pixels<uint32_t> pixels;
        Framebuffer framebuffer(pixels.Address(), pixels.Argument());

        CHECK_EQUAL(3U, framebuffer.Columns());
        CHECK_EQUAL(2U, framebuffer.Rows());

        framebuffer.ClearOutside(framebuffer.Columns(), framebuffer.Rows());

        for (uint32_t y = 0; y < HEIGHT; y++)
        {
            for (uint32_t x = 0; x < Pixels<uint32_t>::STRIDE; x++)
            {
                const bool kept = (x >= WIDTH) || ((x < 24) && (y < 16));

                CHECK_EQUAL(kept ? Pixels<uint32_t>::MARK : 0U, pixels.At(x, y));
            }
        }
    }

    TEST(VideoFramebufferTests, AShapeThatMakesNoSenseIsNotUsable)
    {
        const uint64_t bad[] = {0, VIDEO_ARGUMENT(0, 768, 4096, 4), VIDEO_ARGUMENT(1024, 0, 4096, 4), VIDEO_ARGUMENT(1024, 768, 4095, 4),
                                VIDEO_ARGUMENT(1024, 768, 4092, 4), VIDEO_ARGUMENT(1024, 768, 4096, 3), VIDEO_ARGUMENT(1024, 768, 4096, 8),
                                VIDEO_ARGUMENT(7, 768, 4096, 4)};

        for (const uint64_t argument : bad)
        {
            CHECK_FALSE(Framebuffer(0, argument).Usable());
        }

        CHECK_TRUE(Framebuffer(0, VIDEO_ARGUMENT(1024, 768, 4096, 4)).Usable());
        CHECK_TRUE(Framebuffer(0, VIDEO_ARGUMENT(1024, 768, 2048, 2)).Usable());
    }
}
