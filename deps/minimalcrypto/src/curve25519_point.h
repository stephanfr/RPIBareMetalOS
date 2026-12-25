// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <array>
#include <result>

#include "bytes.h"
#include "field25519.h"

namespace minimalcrypto::detail
{
    //  A point of Ed25519's curve, -x^2 + y^2 = 1 + d x^2 y^2, in extended coordinates: x = X/Z, y = Y/Z, T = XY/Z.
    //
    //      Points are changed in place and copied a coordinate at a time: the compiler turns a whole one's copy into a call to
    //      memcpy, which EL2 and EL3 don't have.  Except for decode(), nothing here depends on the point's value.

    class curve_point
    {
    public:
        curve_point() = default;

        constexpr curve_point(const field_element &x, const field_element &y, const field_element &z, const field_element &t) noexcept
            : x_(x),
              y_(y),
              z_(z),
              t_(t)
        {
        }

        curve_point(const curve_point &) = delete;

        curve_point &operator=(const curve_point &other) noexcept
        {
            x_ = other.x_;
            y_ = other.y_;
            z_ = other.z_;
            t_ = other.t_;

            return *this;
        }

        void set_neutral() noexcept
        {
            x_ = FIELD_ZERO;
            y_ = FIELD_ONE;
            z_ = FIELD_ONE;
            t_ = FIELD_ZERO;
        }

        //  Fails, leaving the point unusable, when the bytes aren't the canonical encoding of a point on the curve.  Its time
        //      depends on them.

        minstd::simple_result decode(byte_view encoded) noexcept;

        minstd::array<uint8_t, 32> encode() const noexcept
        {
            const field_element inverse = z_.inverse();

            minstd::array<uint8_t, 32> bytes = (y_ * inverse).to_bytes();
            bytes[31] |= static_cast<uint8_t>((x_ * inverse).is_odd() << 7);

            return bytes;
        }

        //  Correct for any two points of the curve, equal or not, so a multiplication needs no special cases.

        curve_point &operator+=(const curve_point &other) noexcept;

        curve_point &double_in_place() noexcept;

        void negate() noexcept
        {
            //  A multiplication by 1 brings the limbs back down for the additions ahead.

            x_ = (FIELD_ZERO - x_) * FIELD_ONE;
            t_ = (FIELD_ZERO - t_) * FIELD_ONE;
        }

        void replace_if(uint64_t mask, const curve_point &other) noexcept
        {
            x_.replace_if(mask, other.x_);
            y_.replace_if(mask, other.y_);
            z_.replace_if(mask, other.z_);
            t_.replace_if(mask, other.t_);
        }

        //  Eight times such a point is the neutral one, whose x is 0.

        bool has_small_order() const noexcept
        {
            curve_point multiple;

            multiple = *this;

            return multiple.double_in_place().double_in_place().double_in_place().x_.is_zero();
        }

    private:
        void finish(const field_element &e, const field_element &f, const field_element &g, const field_element &h) noexcept
        {
            x_ = e * f;
            y_ = g * h;
            z_ = f * g;
            t_ = e * h;
        }

        field_element x_;
        field_element y_;
        field_element z_;
        field_element t_;
    };

    inline constexpr field_element CURVE_D(0x34dca135978a3ull, 0x1a8283b156ebdull, 0x5e7a26001c029ull, 0x739c663a03cbbull, 0x52036cee2b6ffull);
    inline constexpr field_element CURVE_2D(0x69b9426b2f159ull, 0x35050762add7aull, 0x3cf44c0038052ull, 0x6738cc7407977ull, 0x2406d9dc56dffull);
    inline constexpr field_element SQRT_MINUS_ONE(0x61b274a0ea0b0ull, 0xd5a5fc8f189dull, 0x7ef5e9cbd0c60ull, 0x78595a6804c9eull, 0x2b8324804fc1dull);

    inline constexpr curve_point BASE_POINT(
        field_element(0x62d608f25d51aull, 0x412a4b4f6592aull, 0x75b7171a4b31dull, 0x1ff60527118feull, 0x216936d3cd6e5ull),
        field_element(0x6666666666658ull, 0x4ccccccccccccull, 0x1999999999999ull, 0x3333333333333ull, 0x6666666666666ull),
        FIELD_ONE,
        field_element(0x68ab3a5b7dda3ull, 0xeea2a5eadbbull, 0x2af8df483c27eull, 0x332b375274732ull, 0x67875f0fd78b7ull));

    inline curve_point &curve_point::operator+=(const curve_point &other) noexcept
    {
        //  RFC 8032's A, B, C and D, each held in the coordinate it replaces, as EL3 has little stack.

        const field_element a = (y_ - x_) * (other.y_ - other.x_);

        y_ = (y_ + x_) * (other.y_ + other.x_);
        t_ = t_ * other.t_ * CURVE_2D;
        z_ = z_ * other.z_;
        z_ = z_ + z_;

        const field_element e = y_ - a;
        const field_element h = y_ + a;

        finish(e, z_ - t_, z_ + t_, h);

        return *this;
    }

    inline curve_point &curve_point::double_in_place() noexcept
    {
        t_ = (x_ + y_).square();
        x_ = x_.square();
        y_ = y_.square();
        z_ = z_.square();
        z_ = z_ + z_;

        const field_element h = x_ + y_;
        const field_element g = x_ - y_;

        finish(h - t_, z_ + g, g, h);

        return *this;
    }

    inline minstd::simple_result curve_point::decode(byte_view encoded) noexcept
    {
        const minstd::unexpected<minstd::simple_success_or_failure> failure(minstd::simple_success_or_failure::FAILURE);
        const uint32_t sign = encoded[31] >> 7;

        y_ = field_element::from_bytes(encoded);
        z_ = FIELD_ONE;

        {
            minstd::array<uint8_t, 32> canonical = y_.to_bytes();

            canonical[31] |= static_cast<uint8_t>(sign << 7);

            for (size_t i = 0; i < canonical.size(); i++)
            {
                if (canonical[i] != encoded[i])
                {
                    return failure;
                }
            }
        }

        //  x^2 = u / v, with u = y^2 - 1 and v = d y^2 + 1.  The candidate root is u v^3 (u v^7)^((p - 5) / 8).  A
        //      multiplication by 1 brings u's limbs down far enough to subtract.

        x_ = y_.square();

        const field_element u = (x_ - FIELD_ONE) * FIELD_ONE;
        const field_element v = x_ * CURVE_D + FIELD_ONE;

        t_ = v.square() * v;
        x_ = (t_.square() * v * u).power_for_root() * t_ * u;

        //  v x^2 is now u, or -u when the root is out by sqrt(-1), or neither when there is none.

        const field_element check = x_.square() * v;

        if (!(check - u).is_zero())
        {
            if (!(check + u).is_zero())
            {
                return failure;
            }

            x_ = x_ * SQRT_MINUS_ONE;
        }

        if (x_.is_odd() != sign)
        {
            if (x_.is_zero())
            {
                return failure;
            }

            x_ = (FIELD_ZERO - x_) * FIELD_ONE;
        }

        t_ = x_ * y_;

        return minstd::simple_result();
    }
} // namespace minimalcrypto::detail
