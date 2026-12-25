// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "../../src/curve25519_point.h"

#include "random_generator.h"

//  The library's own arithmetic, for what no signature can show: a forged one is refused whatever the reason.

namespace
{
    using namespace minimalcrypto;
    using namespace minimalcrypto::detail;

    constexpr char BASE_POINT_ENCODING[] = "5866666666666666666666666666666666666666666666666666666666666666";
    constexpr char NEUTRAL_POINT_ENCODING[] = "0100000000000000000000000000000000000000000000000000000000000000";
    constexpr char FIELD_PRIME[] = "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f";

    bool Decodes(byte_view encoded)
    {
        curve_point point;

        return point.decode(encoded).has_value();
    }

    bool SameEncoding(const curve_point &a, const curve_point &b)
    {
        const minstd::array<uint8_t, 32> encoded_a = a.encode();
        const minstd::array<uint8_t, 32> encoded_b = b.encode();
        bool same = true;

        for (size_t i = 0; i < encoded_a.size(); i++)
        {
            same = same && (encoded_a[i] == encoded_b[i]);
        }

        return same;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(FieldElementTests)
    {
        random_generator random_{from_hex<random_seed>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f")};

        field_element Next()
        {
            uint8_t bytes[32];
            random_.fill(byte_region(bytes));

            return field_element::from_bytes(bytes);
        }
    };

    TEST_GROUP(CurvePointTests)
    {};
#pragma GCC diagnostic pop

    TEST(FieldElementTests, EveryValueHasOneEncoding)
    {
        //  p + n encodes as n, for as many n as fit in 255 bits.

        for (uint8_t n = 0; n < 19; n++)
        {
            hex above(FIELD_PRIME);
            above[0] = static_cast<uint8_t>(above[0] + n);

            const minstd::array<uint8_t, 32> encoded = field_element::from_bytes(above).to_bytes();

            CHECK_EQUAL(n, encoded[0]);

            for (size_t i = 1; i < encoded.size(); i++)
            {
                CHECK_EQUAL(0, encoded[i]);
            }
        }

        CHECK_BYTES("ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", (FIELD_ZERO - FIELD_ONE).to_bytes());
    }

    TEST(FieldElementTests, TheArithmeticIsAFields)
    {
        for (uint32_t i = 0; i < 1000; i++)
        {
            const field_element a = Next();
            const field_element b = Next();
            const field_element c = Next();

            CHECK_TRUE((a * (b + c) - (a * b + a * c) * FIELD_ONE).is_zero());
            CHECK_TRUE((a * b * c - a * (b * c)).is_zero());
            CHECK_TRUE((a.square() - a * a).is_zero());
            CHECK_TRUE((a * a.inverse() - FIELD_ONE).is_zero());
        }

        CHECK_TRUE(FIELD_ZERO.inverse().is_zero());
        CHECK_TRUE((SQRT_MINUS_ONE.square() + FIELD_ONE).is_zero());
        CHECK_TRUE((CURVE_D + CURVE_D - CURVE_2D).is_zero());
    }

    TEST(CurvePointTests, OnlyCanonicalPointsDecode)
    {
        CHECK_TRUE(Decodes(hex(BASE_POINT_ENCODING)));
        CHECK_TRUE(Decodes(hex(NEUTRAL_POINT_ENCODING)));

        //  p + n is never canonical, even when n is a point's y.

        for (uint8_t n = 0; n < 19; n++)
        {
            hex encoded(FIELD_PRIME);

            encoded[0] = static_cast<uint8_t>(encoded[0] + n);
            CHECK_FALSE(Decodes(encoded));

            encoded[31] |= 0x80;
            CHECK_FALSE(Decodes(encoded));
        }

        //  An x of 0 with a sign, for y = 1 and y = -1, then a y with no x.

        CHECK_FALSE(Decodes(hex("0100000000000000000000000000000000000000000000000000000000000080")));
        CHECK_FALSE(Decodes(hex("ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff")));
        CHECK_FALSE(Decodes(hex("0200000000000000000000000000000000000000000000000000000000000000")));
    }

    TEST(CurvePointTests, AdditionIsAGroups)
    {
        curve_point multiple;
        multiple.set_neutral();
        CHECK_BYTES(NEUTRAL_POINT_ENCODING, multiple.encode());

        for (uint32_t n = 0; n < 100; n++)
        {
            curve_point swapped;
            swapped = BASE_POINT;
            swapped += multiple;
            multiple += BASE_POINT;
            CHECK_TRUE(SameEncoding(swapped, multiple));

            curve_point decoded;
            CHECK_TRUE(decoded.decode(multiple.encode()).has_value());
            CHECK_TRUE(SameEncoding(decoded, multiple));

            //  P + P by either formula, then P - P.

            curve_point doubled;
            curve_point added;

            doubled = multiple;
            doubled.double_in_place();
            added = multiple;
            added += multiple;
            CHECK_TRUE(SameEncoding(doubled, added));

            decoded.negate();
            decoded += multiple;
            CHECK_BYTES(NEUTRAL_POINT_ENCODING, decoded.encode());
        }
    }
} // namespace
