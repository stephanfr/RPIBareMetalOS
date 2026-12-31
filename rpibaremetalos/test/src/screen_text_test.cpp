// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <string_view>

#include "../../userland/drivers/video/screen_text.h"

namespace
{
    using minstd::string_view;

    using SmallScreen = ScreenText<8, 4>;

    template <typename Screen>
    void Print(Screen &screen, string_view text)
    {
        for (size_t i = 0; i < text.length(); i++)
        {
            screen.Put(text[i]);
        }
    }

    template <typename Screen>
    bool RowIs(const Screen &screen, uint32_t row, string_view expected)
    {
        for (uint32_t column = 0; column < screen.Columns(); column++)
        {
            if (screen.At(column, row) != expected[column])
            {
                return false;
            }
        }

        return screen.Columns() == expected.length();
    }

    template <typename Screen>
    void CheckRows(const Screen &screen, string_view first, string_view second, string_view third)
    {
        CHECK_TRUE(RowIs(screen, 0, first));
        CHECK_TRUE(RowIs(screen, 1, second));
        CHECK_TRUE(RowIs(screen, 2, third));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ScreenTextTests)
    {};
#pragma GCC diagnostic pop

    TEST(ScreenTextTests, StartsBlankAndShowsWhatIsWritten)
    {
        SmallScreen screen(5, 3);

        CheckRows(screen, "     ", "     ", "     ");

        Print(screen, "ab\nc");

        CheckRows(screen, "ab   ", "c    ", "     ");
    }

    TEST(ScreenTextTests, PlacesOffTheScreenAreBlank)
    {
        SmallScreen screen(5, 3);

        Print(screen, "abcdefghijklmno");

        CHECK_EQUAL(' ', screen.At(5, 0));
        CHECK_EQUAL(' ', screen.At(0, 3));
        CHECK_EQUAL(' ', screen.At(0xFFFFFFFF, 0xFFFFFFFF));
    }

    TEST(ScreenTextTests, CursorKeysMoveWithoutErasing)
    {
        SmallScreen screen(5, 3);

        Print(screen, "abc\rX\n\b\bde\bY");

        CheckRows(screen, "Xbc  ", "dY   ", "     ");

        Print(screen, "\b \b");

        CheckRows(screen, "Xbc  ", "d    ", "     ");
    }

    TEST(ScreenTextTests, FullRowGoesOnInTheNext)
    {
        SmallScreen screen(5, 3);

        Print(screen, "abcdefg");

        CheckRows(screen, "abcde", "fg   ", "     ");
    }

    TEST(ScreenTextTests, ScrollsForAsLongAsLinesCome)
    {
        SmallScreen screen(5, 3);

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
        SmallScreen screen(5, 3);

        Print(screen, "\x7F\x80\xFF");

        CheckRows(screen, "\x7F??  ", "     ", "     ");
    }

    TEST(ScreenTextTests, AScreenLargerThanTheTextCanBeIsUsedInPart)
    {
        SmallScreen screen(100, 100);

        CHECK_EQUAL(8U, screen.Columns());
        CHECK_EQUAL(4U, screen.Rows());

        Print(screen, "1\n2\n3\n4\n12345678X");

        CheckRows(screen, "3       ", "4       ", "12345678");
        CHECK_TRUE(RowIs(screen, 3, "X       "));
    }

    TEST(ScreenTextTests, NoScreenTakesNothing)
    {
        SmallScreen no_columns(0, 3);
        SmallScreen no_rows(5, 0);

        Print(no_columns, "abc\n");
        Print(no_rows, "abc\n");

        CHECK_EQUAL(' ', no_columns.At(0, 0));
        CHECK_EQUAL(' ', no_rows.At(0, 0));
    }
}
