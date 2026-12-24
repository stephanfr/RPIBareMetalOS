// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "platform/board_revision.h"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(BoardRevisionTests)
    {};
#pragma GCC diagnostic pop

    TEST(BoardRevisionTests, OnlyThePi3BPlusTypeIsRecognized)
    {
        CHECK_TRUE(IsRPI3BPlusRevision(0xA020D3));  //  3B+, Sony UK
        CHECK_TRUE(IsRPI3BPlusRevision(0xA020D4));  //  3B+, a later revision

        CHECK_FALSE(IsRPI3BPlusRevision(0xA02082)); //  3B
        CHECK_FALSE(IsRPI3BPlusRevision(0xA22082)); //  3B, Embest
        CHECK_FALSE(IsRPI3BPlusRevision(0x9020E0)); //  3A+
        CHECK_FALSE(IsRPI3BPlusRevision(0xA02100)); //  CM3+
        CHECK_FALSE(IsRPI3BPlusRevision(0xC03111)); //  4B
        CHECK_FALSE(IsRPI3BPlusRevision(0xD04170)); //  5
    }

    TEST(BoardRevisionTests, AnOldStyleCodeIsNeverAPi3BPlus)
    {
        CHECK_FALSE(IsRPI3BPlusRevision(0x000D));   //  the type bits set, but bit 23 clear
        CHECK_FALSE(IsRPI3BPlusRevision(0x00D0));
        CHECK_FALSE(IsRPI3BPlusRevision(0));
    }
}
