// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <array>

#include "bytes.h"

namespace minimalcrypto::detail
{
    __extension__ typedef unsigned __int128 uint128_t;

    //  All ones when 'bit' is 1, zero when it is 0.

    inline uint64_t mask_from_bit(uint64_t bit) noexcept
    {
        return opaque(static_cast<uint64_t>(0) - bit);
    }

    //  An element of the field mod p = 2^255 - 19: five 51-bit limbs, least significant first.  Nothing here branches on a
    //      value or indexes by one, so an element may be secret.
    //
    //      Limbs may run over 51 bits between multiplications.  A product's are just over 2^51.  Products take limbs below
    //      2^54, and what is subtracted must be below 2^53 - 76.  A build with MINIMALCRYPTO_CHECK_LIMBS traps on one that isn't.

    class field_element
    {
    private:
        static constexpr size_t LIMBS = 5;
        static constexpr uint32_t LIMB_BITS = 51;
        static constexpr uint64_t LIMB_MASK = (1ull << LIMB_BITS) - 1;

        static constexpr uint64_t PRODUCT_LIMIT = 1ull << 54;
        static constexpr uint64_t FOUR_P_LOW = 0x1FFFFFFFFFFFB4ull;
        static constexpr uint64_t FOUR_P_HIGH = 0x1FFFFFFFFFFFFCull;

    public:
        field_element() = default;

        constexpr field_element(uint64_t limb0, uint64_t limb1, uint64_t limb2, uint64_t limb3, uint64_t limb4) noexcept
            : limb_{limb0, limb1, limb2, limb3, limb4}
        {
        }

        //  Little-endian.  Bit 255 is ignored: it is a point's sign, or nothing.

        static field_element from_bytes(byte_view bytes) noexcept
        {
            const uint64_t word0 = bytes.le64(0);
            const uint64_t word1 = bytes.le64(8);
            const uint64_t word2 = bytes.le64(16);
            const uint64_t word3 = bytes.le64(24);

            return field_element(word0 & LIMB_MASK, ((word0 >> 51) | (word1 << 13)) & LIMB_MASK, ((word1 >> 38) | (word2 << 26)) & LIMB_MASK,
                                 ((word2 >> 25) | (word3 << 39)) & LIMB_MASK, (word3 >> 12) & LIMB_MASK);
        }

        //  Fully reduced, so each element has one encoding.

        minstd::array<uint8_t, 32> to_bytes() const noexcept;

        friend field_element operator+(const field_element &a, const field_element &b) noexcept
        {
            return field_element(a.limb_[0] + b.limb_[0], a.limb_[1] + b.limb_[1], a.limb_[2] + b.limb_[2], a.limb_[3] + b.limb_[3],
                                 a.limb_[4] + b.limb_[4]);
        }

        //  Adds 4p first, so no limb goes below zero.

        friend field_element operator-(const field_element &a, const field_element &b) noexcept
        {
            b.check_limbs_below(FOUR_P_LOW);

            return field_element((a.limb_[0] + FOUR_P_LOW) - b.limb_[0], (a.limb_[1] + FOUR_P_HIGH) - b.limb_[1],
                                 (a.limb_[2] + FOUR_P_HIGH) - b.limb_[2], (a.limb_[3] + FOUR_P_HIGH) - b.limb_[3],
                                 (a.limb_[4] + FOUR_P_HIGH) - b.limb_[4]);
        }

        //  Products are out of line: inlined, they make a point's arithmetic bigger than a Cortex-A53's instruction cache.

        [[gnu::noinline]] friend field_element operator*(const field_element &a, const field_element &b) noexcept
        {
            a.check_limbs_below(PRODUCT_LIMIT);
            b.check_limbs_below(PRODUCT_LIMIT);

            const uint64_t a0 = a.limb_[0], a1 = a.limb_[1], a2 = a.limb_[2], a3 = a.limb_[3], a4 = a.limb_[4];
            const uint64_t b0 = b.limb_[0], b1 = b.limb_[1], b2 = b.limb_[2], b3 = b.limb_[3], b4 = b.limb_[4];

            //  What passes 2^255 comes back in at the bottom, times 19.

            const uint64_t b1_19 = b1 * 19, b2_19 = b2 * 19, b3_19 = b3 * 19, b4_19 = b4 * 19;

            return carried(wide(a0, b0) + wide(a1, b4_19) + wide(a2, b3_19) + wide(a3, b2_19) + wide(a4, b1_19),
                           wide(a0, b1) + wide(a1, b0) + wide(a2, b4_19) + wide(a3, b3_19) + wide(a4, b2_19),
                           wide(a0, b2) + wide(a1, b1) + wide(a2, b0) + wide(a3, b4_19) + wide(a4, b3_19),
                           wide(a0, b3) + wide(a1, b2) + wide(a2, b1) + wide(a3, b0) + wide(a4, b4_19),
                           wide(a0, b4) + wide(a1, b3) + wide(a2, b2) + wide(a3, b1) + wide(a4, b0));
        }

        [[gnu::noinline]] field_element square() const noexcept
        {
            check_limbs_below(PRODUCT_LIMIT);

            const uint64_t a0 = limb_[0], a1 = limb_[1], a2 = limb_[2], a3 = limb_[3], a4 = limb_[4];
            const uint64_t a0_2 = a0 * 2, a1_2 = a1 * 2, a3_19 = a3 * 19, a4_19 = a4 * 19;

            return carried(wide(a0, a0) + wide(a1_2, a4_19) + wide(a2 * 2, a3_19),
                           wide(a0_2, a1) + wide(a2 * 2, a4_19) + wide(a3, a3_19),
                           wide(a0_2, a2) + wide(a1, a1) + wide(a3 * 2, a4_19),
                           wide(a0_2, a3) + wide(a1_2, a2) + wide(a4, a4_19),
                           wide(a0_2, a4) + wide(a1_2, a3) + wide(a2, a2));
        }

        field_element square_times(uint32_t count) const noexcept
        {
            field_element result = *this;

            for (uint32_t i = 0; i < count; i++)
            {
                result = result.square();
            }

            return result;
        }

        //  To the power (p - 5) / 8 = 2^252 - 3, which finds square roots.

        field_element power_for_root() const noexcept;

        //  0 has no inverse, and gives 0.

        field_element inverse() const noexcept
        {
            //  The power p - 2, as p - 2 = 8 * (2^252 - 3) + 3.

            return power_for_root().square_times(3) * square() * *this;
        }

        uint32_t is_odd() const noexcept
        {
            return to_bytes()[0] & 1;
        }

        bool is_zero() const noexcept
        {
            const minstd::array<uint8_t, 32> bytes = to_bytes();
            uint32_t bits = 0;

            for (size_t i = 0; i < bytes.size(); i++)
            {
                bits |= bytes[i];
            }

            return opaque(bits) == 0;
        }

        //  Becomes 'other' where 'mask', all ones or zero, is all ones.

        void replace_if(uint64_t mask, const field_element &other) noexcept
        {
            for (size_t i = 0; i < LIMBS; i++)
            {
                limb_[i] ^= mask & (limb_[i] ^ other.limb_[i]);
            }
        }

        static void swap_if(uint64_t mask, field_element &a, field_element &b) noexcept
        {
            for (size_t i = 0; i < LIMBS; i++)
            {
                const uint64_t difference = mask & (a.limb_[i] ^ b.limb_[i]);

                a.limb_[i] ^= difference;
                b.limb_[i] ^= difference;
            }
        }

    private:
        static uint128_t wide(uint64_t a, uint64_t b) noexcept
        {
            return static_cast<uint128_t>(a) * b;
        }

        static field_element carried(uint128_t r0, uint128_t r1, uint128_t r2, uint128_t r3, uint128_t r4) noexcept
        {
            r1 += static_cast<uint64_t>(r0 >> LIMB_BITS);
            r2 += static_cast<uint64_t>(r1 >> LIMB_BITS);
            r3 += static_cast<uint64_t>(r2 >> LIMB_BITS);
            r4 += static_cast<uint64_t>(r3 >> LIMB_BITS);

            const uint64_t low = (static_cast<uint64_t>(r0) & LIMB_MASK) + (static_cast<uint64_t>(r4 >> LIMB_BITS) * 19);

            return field_element(low & LIMB_MASK, (static_cast<uint64_t>(r1) & LIMB_MASK) + (low >> LIMB_BITS), static_cast<uint64_t>(r2) & LIMB_MASK,
                                 static_cast<uint64_t>(r3) & LIMB_MASK, static_cast<uint64_t>(r4) & LIMB_MASK);
        }

        void check_limbs_below([[maybe_unused]] uint64_t limit) const noexcept
        {
#ifdef MINIMALCRYPTO_CHECK_LIMBS
            for (size_t i = 0; i < LIMBS; i++)
            {
                if (limb_[i] >= limit)
                {
                    __builtin_trap();
                }
            }
#endif
        }

        uint64_t limb_[LIMBS];
    };

    inline minstd::array<uint8_t, 32> field_element::to_bytes() const noexcept
    {
        uint64_t limb[LIMBS] = {limb_[0], limb_[1], limb_[2], limb_[3], limb_[4]};
        uint64_t carry = 0;

        for (uint32_t pass = 0; pass < 2; pass++)
        {
            for (size_t i = 0; i < LIMBS; i++)
            {
                limb[i] += carry;
                carry = limb[i] >> LIMB_BITS;
                limb[i] &= LIMB_MASK;
            }

            carry *= 19;
        }

        limb[0] += carry;

        //  Now below 2^255 + 19, so at most one p too many: exactly when adding 19 carries out of bit 255.

        carry = 19;

        for (size_t i = 0; i < LIMBS; i++)
        {
            carry = (limb[i] + carry) >> LIMB_BITS;
        }

        carry = opaque(carry) * 19;

        for (size_t i = 0; i < LIMBS; i++)
        {
            limb[i] += carry;
            carry = limb[i] >> LIMB_BITS;
            limb[i] &= LIMB_MASK;
        }

        const uint64_t words[4] = {limb[0] | (limb[1] << 51), (limb[1] >> 13) | (limb[2] << 38), (limb[2] >> 26) | (limb[3] << 25),
                                   (limb[3] >> 39) | (limb[4] << 12)};

        minstd::array<uint8_t, 32> bytes;

        for (size_t i = 0; i < bytes.size(); i++)
        {
            bytes[i] = static_cast<uint8_t>(words[i / 8] >> (8 * (i % 8)));
        }

        return bytes;
    }

    //  A run of N one bits is the power 2^N - 1, and squaring it M times makes room for M more.

    inline field_element field_element::power_for_root() const noexcept
    {
        field_element power = square();
        field_element ones_10 = power.square_times(2) * *this;      //  the power 9

        power = (ones_10 * power).square() * ones_10;               //  5 ones
        ones_10 = power.square_times(5) * power;

        power = ones_10.square_times(10) * ones_10;                 //  20 ones
        power = power.square_times(20) * power;                     //  40 ones

        const field_element ones_50 = power.square_times(10) * ones_10;

        power = ones_50.square_times(50) * ones_50;                 //  100 ones
        power = power.square_times(100) * power;                    //  200 ones
        power = power.square_times(50) * ones_50;                   //  250 ones

        return power.square_times(2) * *this;
    }

    inline constexpr field_element FIELD_ZERO(0, 0, 0, 0, 0);
    inline constexpr field_element FIELD_ONE(1, 0, 0, 0, 0);
} // namespace minimalcrypto::detail
