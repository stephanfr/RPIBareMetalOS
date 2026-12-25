// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "x25519.h"

#include <utility>

#include "field25519.h"
#include "wiped.h"

namespace minimalcrypto
{
    namespace
    {
        using detail::FIELD_ONE;
        using detail::FIELD_ZERO;
        using detail::field_element;
        using detail::mask_from_bit;
        using detail::wiped;

        using coordinate = minstd::array<uint8_t, 32>;

        constexpr uint8_t BASE_COORDINATE[32] = {9};
        constexpr field_element A24(121665, 0, 0, 0, 0);
        constexpr size_t SCALAR_BITS = 255;

        struct ladder_state
        {
            field_element x2_;
            field_element z2_;
            field_element x3_;
            field_element z3_;
        };

        //  The Montgomery ladder of RFC 7748, section 5: the same steps for every bit, which only decides whether the two
        //      points change places.

        [[gnu::noinline]] coordinate multiply(const x25519_scalar &scalar, byte_view point) noexcept
        {
            const field_element x1 = field_element::from_bytes(point);

            wiped<ladder_state> state;
            field_element &x2 = state->x2_;
            field_element &z2 = state->z2_;
            field_element &x3 = state->x3_;
            field_element &z3 = state->z3_;

            x2 = FIELD_ONE;
            z2 = FIELD_ZERO;
            x3 = x1;
            z3 = FIELD_ONE;

            const auto scalar_bit = [&scalar](size_t index) -> uint64_t {
                //  The clamping of RFC 7748: a multiple of 8, with bit 254 set.

                return (index < 3) ? 0 : (index == 254) ? 1 : (scalar.expose()[index / 8] >> (index % 8)) & 1u;
            };

            uint64_t swapped = 0;

            for (size_t index = SCALAR_BITS; index-- > 0;)
            {
                const uint64_t bit = scalar_bit(index);
                const uint64_t swap = mask_from_bit(swapped ^ bit);

                field_element::swap_if(swap, x2, x3);
                field_element::swap_if(swap, z2, z3);
                swapped = bit;

                const field_element a = x2 + z2;
                const field_element b = x2 - z2;
                const field_element da = (x3 - z3) * a;
                const field_element cb = (x3 + z3) * b;
                const field_element aa = a.square();
                const field_element bb = b.square();
                const field_element e = aa - bb;

                x3 = (da + cb).square();
                z3 = (da - cb).square() * x1;
                x2 = aa * bb;
                z2 = (aa + e * A24) * e;
            }

            //  The last bits are clear, so nothing is left swapped.

            return (x2 * z2.inverse()).to_bytes();
        }
    } // namespace

    x25519_private_key::x25519_private_key(random_generator &random) noexcept
        : x25519_private_key(random.next<x25519_scalar>())
    {
    }

    x25519_private_key::x25519_private_key(x25519_scalar &&scalar) noexcept
        : scalar_(minstd::move(scalar)),
          public_key_(multiply(scalar_, BASE_COORDINATE))
    {
        declassify(public_key_);
    }

    x25519_private_key::agree_result x25519_private_key::agree(const x25519_public_key &other) const noexcept
    {
        wiped<coordinate> result;

        byte_region(result.value_).put(multiply(scalar_, other));

        uint32_t bits = 0;

        for (size_t i = 0; i < result.value_.size(); i++)
        {
            bits |= result.value_[i];
        }

        const bool is_zero = opaque(bits) == 0;
        declassify(is_zero);

        if (is_zero)
        {
            return minstd::unexpected(x25519_result_code::BAD_PUBLIC_KEY);
        }

        return x25519_shared_secret(result.value_);
    }
} // namespace minimalcrypto
