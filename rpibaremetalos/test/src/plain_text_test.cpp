// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "task/plain_text.h"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(PlainTextTests)
    {};
#pragma GCC diagnostic pop

    TEST(PlainTextTests, KeepsOnlyPrintableAsciiNewlinesAndTabs)
    {
        for (uint32_t value = 0; value <= 0xFF; value++)
        {
            const char c = static_cast<char>(value);
            const bool kept = ((value >= 0x20) && (value <= 0x7E)) || (value == '\n') || (value == '\t');

            CHECK_EQUAL(value + (kept ? 0x1000 : 0), value + ((PlainText<4>(minstd::string_view(&c, 1)).length() == 1) ? 0x1000 : 0));
        }
    }

    TEST(PlainTextTests, DropsControlCharactersFromWithinText)
    {
        STRCMP_EQUAL("a[2Jb\n\tc", PlainText<32>("a\033[2Jb\r\n\tc\b\177\302\233").c_str());
        STRCMP_EQUAL("", PlainText<32>("\033\r\a").c_str());
        STRCMP_EQUAL("", PlainText<32>("").c_str());
    }

    TEST(PlainTextTests, CutsOffWhatDoesNotFit)
    {
        STRCMP_EQUAL("abcd", PlainText<4>("abcd").c_str());
        STRCMP_EQUAL("abcd", PlainText<4>("a\rbcdef").c_str());
    }
}
