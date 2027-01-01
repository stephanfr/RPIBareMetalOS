// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>

#include <fixed_string>
#include <string_view>

//  'text' with only its printable ASCII characters, newlines and tabs, so that an unsigned program can't move the cursor or redraw
//      the screen to pass for the command line.  Bytes from 0x80 on go too: to a terminal some are control characters.

template <size_t LENGTH>
minstd::fixed_string<LENGTH> PlainText(minstd::string_view text)
{
    minstd::fixed_string<LENGTH> plain;

    for (size_t i = 0; (i < text.length()) && (plain.length() < LENGTH); i++)
    {
        const char c = text[i];

        if (((c >= ' ') && (c <= '~')) || (c == '\n') || (c == '\t'))
        {
            plain.push_back(c);
        }
    }

    return plain;
}
