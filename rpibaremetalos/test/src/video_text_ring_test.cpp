// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <string_view>

#include "../../userland/drivers/video/text_reader.h"
#include "devices/video/video_text_ring.h"

namespace
{
    using minstd::string_view;

    alignas(8) uint8_t data_area[VIDEO_DATA_SIZE];

    //  Keeps the last of what it is given, and how much there was.

    class Recorder
    {
    public:
        void Put(char c)
        {
            if (count_ < sizeof(first_))
            {
                first_[count_] = c;
            }

            last_ = c;
            count_++;
        }

        string_view First(size_t length) const
        {
            return string_view(first_, length);
        }

        uint64_t count_ = 0;
        char last_ = 0;

    private:
        char first_[64] = {};
    };

    //  Lines of nine digits, each the line's number.

    void AppendLines(VideoTextRing &ring, uint32_t first, uint32_t count)
    {
        for (uint32_t line = first; line < first + count; line++)
        {
            char text[10];
            uint32_t rest = line;

            for (uint32_t digit = 9; digit-- > 0;)
            {
                text[digit] = static_cast<char>('0' + (rest % 10));
                rest /= 10;
            }

            text[9] = '\n';
            ring.Append(string_view(text, sizeof(text)));
        }
    }

    //  Checks that the lines it gets are whole, and follow one another except where told that some may be missing.

    class LineChecker
    {
    public:
        void Put(char c)
        {
            if (c != '\n')
            {
                torn_ |= (c < '0') || (c > '9');
                value_ = (value_ * 10) + static_cast<uint32_t>(c - '0');
                digits_++;
                return;
            }

            if (digits_ == 0)
            {
                blank_lines_++;
                return;
            }

            torn_ |= (digits_ != 9);
            gaps_ += ((lines_ != 0) && (value_ != last_ + 1)) ? 1 : 0;
            first_ = (lines_ == 0) ? value_ : first_;
            last_ = value_;
            lines_++;
            value_ = 0;
            digits_ = 0;
        }

        bool torn_ = false;
        uint32_t blank_lines_ = 0;
        uint32_t gaps_ = 0;
        uint32_t lines_ = 0;
        uint32_t first_ = 0;
        uint32_t last_ = 0;

    private:
        uint32_t value_ = 0;
        uint32_t digits_ = 0;
    };

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(VideoTextRingTests)
    {
        void setup() override
        {
            for (uint8_t &byte : data_area)
            {
                byte = 0;
            }
        }
    };
#pragma GCC diagnostic pop

    TEST(VideoTextRingTests, TextIsReadOnceAndInOrder)
    {
        VideoTextRing ring(data_area);
        TextReader reader(data_area);
        Recorder screen;

        reader.ReadTo(screen);
        CHECK_EQUAL(0ULL, screen.count_);

        ring.Append("hello, ");
        ring.Append("");
        ring.Append("screen\n");
        reader.ReadTo(screen);
        reader.ReadTo(screen);

        CHECK_EQUAL(14ULL, screen.count_);
        CHECK_TRUE(screen.First(14) == "hello, screen\n");
    }

    TEST(VideoTextRingTests, AReaderThatKeepsUpGetsEverythingAsTheRingWraps)
    {
        VideoTextRing ring(data_area);
        TextReader reader(data_area);
        LineChecker screen;

        for (uint32_t round = 0; round < 100; round++)
        {
            AppendLines(ring, round * 1000, 1000);
            reader.ReadTo(screen);
        }

        CHECK_FALSE(screen.torn_);
        CHECK_EQUAL(100000U, screen.lines_);
        CHECK_EQUAL(0U, screen.gaps_);
    }

    TEST(VideoTextRingTests, ANewReaderGetsTheLinesTheRingStillHas)
    {
        VideoTextRing ring(data_area);

        AppendLines(ring, 0, 20000);

        TextReader reader(data_area);
        LineChecker screen;

        reader.ReadTo(screen);

        CHECK_FALSE(screen.torn_);
        CHECK_EQUAL(19999U, screen.last_);
        CHECK_EQUAL(0U, screen.gaps_);
        CHECK_EQUAL(1U, screen.blank_lines_);       //  the end of a line that is partly lost
        CHECK_TRUE(screen.lines_ > (VIDEO_TEXT_KEPT / 10) - 2);
    }

    TEST(VideoTextRingTests, AReaderThatFellBehindGoesOnAtAWholeLine)
    {
        VideoTextRing ring(data_area);
        TextReader reader(data_area);
        LineChecker screen;

        AppendLines(ring, 0, 10);
        reader.ReadTo(screen);

        AppendLines(ring, 10, 30000);
        reader.ReadTo(screen);

        CHECK_FALSE(screen.torn_);
        CHECK_EQUAL(30009U, screen.last_);
        CHECK_EQUAL(1U, screen.gaps_);
    }

    //  Text that comes as the reader puts the last on the screen, enough to overwrite what it would read next.

    TEST(VideoTextRingTests, TextOverwrittenWhileItIsReadIsNotShown)
    {
        class SlowScreen
        {
        public:
            explicit SlowScreen(VideoTextRing &ring)
                : ring_(ring)
            {
            }

            void Put(char c)
            {
                if (count_++ == 100)
                {
                    AppendLines(ring_, 5000, 20000);
                }

                after_ += (c == 'x') ? 1 : 0;
            }

            uint32_t count_ = 0;
            uint32_t after_ = 0;

        private:
            VideoTextRing &ring_;
        };

        VideoTextRing ring(data_area);

        for (uint32_t i = 0; i < 1000; i++)
        {
            ring.Append("x");
        }

        TextReader reader(data_area);
        SlowScreen screen(ring);

        reader.ReadTo(screen);

        CHECK_EQUAL(256U, screen.after_);           //  what it had copied, and then nothing of the rest
        CHECK_EQUAL(256U, screen.count_);
    }
}
