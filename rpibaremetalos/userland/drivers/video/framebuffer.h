// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The screen's pixels, as cells of one 8x8 character each.  The memory is Normal non-cacheable: Finish() is all it takes for
//      the display to see what was drawn.

class Framebuffer
{
public:
    static constexpr uint32_t CELL_SIZE = 8;

    //  'argument' is the driver's own (video.h).

    Framebuffer(uint64_t pixels, uint64_t argument);

    //  False for a shape that makes no sense: draw nothing then.

    bool Usable() const;

    uint32_t Columns() const
    {
        return width_ / CELL_SIZE;
    }

    uint32_t Rows() const
    {
        return height_ / CELL_SIZE;
    }

    void DrawCharacter(uint32_t column, uint32_t row, char c);

    //  What is right of the first 'columns' and below the first 'rows'.

    void ClearOutside(uint32_t columns, uint32_t rows);

    static void Finish()
    {
#ifdef __aarch64__
        __asm__ volatile("dsb st" ::: "memory");
#endif
    }

private:
    static constexpr uint32_t FOREGROUND = 0x0000FF00;      //  0x00RRGGBB
    static constexpr uint32_t BACKGROUND = 0x00000000;

    const uint64_t pixels_;
    const uint32_t width_;
    const uint32_t height_;
    const uint32_t pitch_;
    const uint32_t bytes_per_pixel_;

    uint32_t Native(uint32_t color) const;
    void WritePixel(uint32_t x, uint32_t y, uint32_t native_color);
};
