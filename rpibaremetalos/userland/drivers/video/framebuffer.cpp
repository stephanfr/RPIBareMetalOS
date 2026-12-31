// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "framebuffer.h"

#include "font_8x8.h"
#include "video.h"

Framebuffer::Framebuffer(uint64_t pixels, uint64_t argument)
    : pixels_(pixels),
      width_(VIDEO_WIDTH(argument)),
      height_(VIDEO_HEIGHT(argument)),
      pitch_(VIDEO_PITCH(argument)),
      bytes_per_pixel_(VIDEO_BYTES_PER_PIXEL(argument))
{
}

bool Framebuffer::Usable() const
{
    return ((bytes_per_pixel_ == 2) || (bytes_per_pixel_ == 4)) && ((pitch_ % bytes_per_pixel_) == 0) && (pitch_ >= width_ * bytes_per_pixel_) &&
           (Columns() != 0) && (Rows() != 0);
}

void Framebuffer::DrawCharacter(uint32_t column, uint32_t row, char c)
{
    const unsigned char *glyph = font8x8_basic[static_cast<uint8_t>(c) % 128];

    const uint32_t foreground = Native(FOREGROUND);
    const uint32_t background = Native(BACKGROUND);

    for (uint32_t y = 0; y < CELL_SIZE; y++)
    {
        for (uint32_t x = 0; x < CELL_SIZE; x++)
        {
            WritePixel((column * CELL_SIZE) + x, (row * CELL_SIZE) + y, ((glyph[y] & (1u << x)) != 0) ? foreground : background);
        }
    }
}

void Framebuffer::ClearOutside(uint32_t columns, uint32_t rows)
{
    const uint32_t background = Native(BACKGROUND);

    for (uint32_t y = 0; y < height_; y++)
    {
        for (uint32_t x = (y < rows * CELL_SIZE) ? (columns * CELL_SIZE) : 0; x < width_; x++)
        {
            WritePixel(x, y, background);
        }
    }
}

uint32_t Framebuffer::Native(uint32_t color) const
{
    if (bytes_per_pixel_ == 4)
    {
        return color;
    }

    const uint32_t red = (color >> 16) & 0xFF;
    const uint32_t green = (color >> 8) & 0xFF;
    const uint32_t blue = color & 0xFF;

    return ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3);
}

void Framebuffer::WritePixel(uint32_t x, uint32_t y, uint32_t native_color)
{
    const uint64_t address = pixels_ + (static_cast<uint64_t>(y) * pitch_) + (static_cast<uint64_t>(x) * bytes_per_pixel_);

    if (bytes_per_pixel_ == 2)
    {
        *reinterpret_cast<volatile uint16_t *>(address) = static_cast<uint16_t>(native_color);
    }
    else
    {
        *reinterpret_cast<volatile uint32_t *>(address) = native_color;
    }
}
