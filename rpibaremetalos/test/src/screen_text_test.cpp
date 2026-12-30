// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "devices/video/screen_text.h"

#include "heaps.h"

namespace
{
    using minstd::string_view;

    void Print(ScreenText &screen, string_view text)
    {
        for (size_t i = 0; i < text.length(); i++)
        {
            screen.Put(text[i]);
        }
    }

    void CheckRows(const ScreenText &screen, string_view first, string_view second, string_view third)
    {
        CHECK_TRUE(screen.Row(0) == first);
        CHECK_TRUE(screen.Row(1) == second);
        CHECK_TRUE(screen.Row(2) == third);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ScreenTextTests)
    {};
#pragma GCC diagnostic pop

    TEST(ScreenTextTests, StartsBlankAndShowsWhatIsWritten)
    {
        ScreenText screen(__os_dynamic_heap_resource, 5, 3);

        CheckRows(screen, "     ", "     ", "     ");

        Print(screen, "ab\nc");

        CheckRows(screen, "ab   ", "c    ", "     ");
        CHECK_EQUAL(0, screen.Row(3).length());
    }

    TEST(ScreenTextTests, CursorKeysMoveWithoutErasing)
    {
        ScreenText screen(__os_dynamic_heap_resource, 5, 3);

        Print(screen, "abc\rX\n\b\bde\bY");

        CheckRows(screen, "Xbc  ", "dY   ", "     ");

        Print(screen, "\b \b");

        CheckRows(screen, "Xbc  ", "d    ", "     ");
    }

    TEST(ScreenTextTests, FullRowGoesOnInTheNext)
    {
        ScreenText screen(__os_dynamic_heap_resource, 5, 3);

        Print(screen, "abcdefg");

        CheckRows(screen, "abcde", "fg   ", "     ");
    }

    TEST(ScreenTextTests, ScrollsForAsLongAsLinesCome)
    {
        ScreenText screen(__os_dynamic_heap_resource, 5, 3);

        Print(screen, "1\n2\n3");
        CheckRows(screen, "1    ", "2    ", "3    ");

        Print(screen, "\n");
        CheckRows(screen, "2    ", "3    ", "     ");

        for (char c = 'a'; c <= 'z'; c++)
        {
            screen.Put(c);
            screen.Put(c);
            screen.Put('\n');
        }

        CheckRows(screen, "yy   ", "zz   ", "     ");
    }

    TEST(ScreenTextTests, CharactersWithoutAGlyphBecomeQuestionMarks)
    {
        ScreenText screen(__os_dynamic_heap_resource, 5, 3);

        Print(screen, "\x7F\x80\xFF");

        CheckRows(screen, "\x7F??  ", "     ", "     ");
    }

    TEST(ScreenTextTests, NoScreenTakesNothing)
    {
        ScreenText screen(__os_dynamic_heap_resource, 0, 0);

        Print(screen, "abc\n");

        CHECK_EQUAL(0, screen.Row(0).length());
    }
}
