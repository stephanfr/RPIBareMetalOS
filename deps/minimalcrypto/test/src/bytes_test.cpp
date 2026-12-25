// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "bytes.h"

namespace
{
    using namespace minimalcrypto;

    constexpr uint8_t COUNTING[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};

    //  Another library's view, as minimaltcpip::byte_view is.

    struct foreign_view
    {
        const uint8_t *data() const
        {
            return COUNTING;
        }

        size_t length() const
        {
            return sizeof(COUNTING);
        }
    };

    using test_bytes = public_bytes<4, struct test_purpose>;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ByteViewTests)
    {};

    TEST_GROUP(ByteRegionTests)
    {};

    TEST_GROUP(PublicBytesTests)
    {};
#pragma GCC diagnostic pop

    TEST(ByteViewTests, ReadsPastTheEndGiveZeros)
    {
        const byte_view view(COUNTING);

        CHECK_EQUAL(9, view[8]);
        CHECK_EQUAL(0, view[9]);
        CHECK_EQUAL(0, view[SIZE_MAX]);

        CHECK_EQUAL(0x06070809u, view.be32(5));
        CHECK_EQUAL(0u, view.be32(6));
        CHECK_EQUAL(0u, view.le32(SIZE_MAX));
        CHECK_EQUAL(0u, view.be64(2));
        CHECK_EQUAL(0u, view.le64(SIZE_MAX - 3));
        CHECK_EQUAL(0u, byte_view().be64(0));
    }

    TEST(ByteViewTests, WordsAreReadInEitherOrderAtAnyAlignment)
    {
        const byte_view view(COUNTING);

        CHECK_TRUE(view.be64(1) == 0x0203040506070809ull);
        CHECK_TRUE(view.le64(1) == 0x0908070605040302ull);
        CHECK_EQUAL(0x02030405u, view.be32(1));
        CHECK_EQUAL(0x05040302u, view.le32(1));
    }

    TEST(ByteViewTests, SubviewsAreCutToTheView)
    {
        const byte_view view(COUNTING);

        CHECK_EQUAL(9u, view.first(100).length());
        CHECK_EQUAL(2u, view.subview(7).length());
        CHECK_EQUAL(8, view.subview(7)[0]);
        CHECK_EQUAL(0u, view.subview(9).length());
        CHECK_EQUAL(0u, view.subview(SIZE_MAX, SIZE_MAX).length());
        CHECK_TRUE(byte_view(nullptr, 5).empty());
        CHECK_TRUE(byte_view(COUNTING, 0).data() == nullptr);
    }

    TEST(ByteViewTests, AnotherLibrarysViewConverts)
    {
        const byte_view view = foreign_view();

        POINTERS_EQUAL(COUNTING, view.data());
        CHECK_EQUAL(sizeof(COUNTING), view.length());
    }

    TEST(ByteRegionTests, WritesAreCutToTheRegion)
    {
        uint8_t bytes[6] = {};
        const byte_region middle = byte_region(bytes).subregion(1, 4);

        middle.put(COUNTING);
        CHECK_BYTES("000102030400", bytes);

        middle.exclusive_or(COUNTING);
        CHECK_BYTES("000000000000", bytes);

        middle.subregion(3).put(COUNTING);
        middle.subregion(4).put(COUNTING);
        CHECK_BYTES("000000000100", bytes);

        middle.clear();
        CHECK_BYTES("000000000000", bytes);
    }

    TEST(PublicBytesTests, OnlyTheRightLengthConverts)
    {
        CHECK_TRUE(test_bytes::from_bytes(byte_view(COUNTING).first(4)).has_value());

        for (const size_t length : {0, 3, 5, 9})
        {
            CHECK_EQUAL(static_cast<int>(bytes_result_code::WRONG_LENGTH),
                        static_cast<int>(test_bytes::from_bytes(byte_view(COUNTING).first(length)).result_code()));
        }
    }

    TEST(PublicBytesTests, ADifferenceInAnyBitIsSeen)
    {
        const test_bytes original({1, 2, 3, 4});

        CHECK_TRUE(original == test_bytes({1, 2, 3, 4}));

        for (size_t bit = 0; bit < 32; bit++)
        {
            uint8_t changed[4] = {1, 2, 3, 4};

            changed[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
            CHECK_FALSE(original == test_bytes(changed));
        }
    }
} // namespace
