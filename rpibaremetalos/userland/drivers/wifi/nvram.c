// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.
//
// Adapted from bwfm_nvram_convert() in OpenBSD's sys/dev/ic/bwfm.c, which carries this notice:
//
// Copyright (c) 2010-2016 Broadcom Corporation
// Copyright (c) 2016,2017 Patrick Wildt <patrick@blueri.se>
//
// Permission to use, copy, modify, and/or distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

#include "nvram.h"

uint32_t NvramCondense(const uint8_t *text, uint32_t length, uint8_t *out, uint32_t capacity)
{
    uint32_t written = 0;
    uint32_t line = 0;          //  characters kept on this line
    int skip = 0;               //  in a comment

    for (uint32_t i = 0; i < length; i++)
    {
        const uint8_t c = text[i];

        if (c == '\n')
        {
            if (line > 0)
            {
                if (written >= capacity)
                {
                    return 0;
                }

                out[written++] = '\0';
            }

            line = 0;
            skip = 0;
            continue;
        }

        if (skip || (c == '\r'))
        {
            continue;
        }

        //  A comment starts only a line.

        if ((c == '#') && (line == 0))
        {
            skip = 1;
            continue;
        }

        if (written >= capacity)
        {
            return 0;
        }

        out[written++] = c;
        line++;
    }

    const uint32_t padded = (written + 1 + 3) & ~3u;

    if ((padded < written) || (padded + 4 > capacity))
    {
        return 0;
    }

    while (written < padded)
    {
        out[written++] = '\0';
    }

    const uint32_t words = (written / 4) & 0xFFFF;
    const uint32_t token = words | ((~words & 0xFFFF) << 16);

    out[written++] = (uint8_t)token;
    out[written++] = (uint8_t)(token >> 8);
    out[written++] = (uint8_t)(token >> 16);
    out[written++] = (uint8_t)(token >> 24);

    return written;
}
