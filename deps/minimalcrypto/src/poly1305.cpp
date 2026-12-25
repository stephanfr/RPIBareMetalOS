// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "poly1305.h"

#include "field25519.h"

namespace minimalcrypto
{
    namespace
    {
        using detail::uint128_t;

        constexpr uint64_t LOW_MASK = (1ull << 44) - 1;
        constexpr uint64_t TOP_MASK = (1ull << 42) - 1;

        //  2^128, in the top limb: the bit past the end of a whole block.

        constexpr uint64_t BLOCK_END_BIT = 1ull << 40;

        inline uint128_t wide(uint64_t a, uint64_t b) noexcept
        {
            return static_cast<uint128_t>(a) * b;
        }
    } // namespace

    poly1305::poly1305(const poly1305_key &one_time_key) noexcept
    {
        const uint64_t low = one_time_key.expose().le64(0);
        const uint64_t high = one_time_key.expose().le64(8);

        //  The bits RFC 8439 clears.

        multiplier_[0] = low & 0xFFC0FFFFFFFull;
        multiplier_[1] = ((low >> 44) | (high << 20)) & 0xFFFFFC0FFFFull;
        multiplier_[2] = (high >> 24) & 0x00FFFFFFC0Full;

        mask_[0] = one_time_key.expose().le64(16);
        mask_[1] = one_time_key.expose().le64(24);
    }

    poly1305::~poly1305()
    {
        wipe(multiplier_);
        wipe(sum_);
        wipe(mask_);
        wipe(block_);
    }

    void poly1305::add_block(byte_view block, uint64_t top_bit) noexcept
    {
        const uint64_t low = block.le64(0);
        const uint64_t high = block.le64(8);

        const uint64_t h0 = sum_[0] + (low & LOW_MASK);
        const uint64_t h1 = sum_[1] + (((low >> 44) | (high << 20)) & LOW_MASK);
        const uint64_t h2 = sum_[2] + ((high >> 24) | top_bit);

        //  What passes 2^130 comes back in times 5, and times 4 more as the limbs hold 132 bits.

        const uint64_t r0 = multiplier_[0];
        const uint64_t r1 = multiplier_[1];
        const uint64_t r2 = multiplier_[2];
        const uint64_t r1_20 = r1 * 20;
        const uint64_t r2_20 = r2 * 20;

        const uint128_t d0 = wide(h0, r0) + wide(h1, r2_20) + wide(h2, r1_20);
        const uint128_t d1 = wide(h0, r1) + wide(h1, r0) + wide(h2, r2_20) + static_cast<uint64_t>(d0 >> 44);
        const uint128_t d2 = wide(h0, r2) + wide(h1, r1) + wide(h2, r0) + static_cast<uint64_t>(d1 >> 44);

        const uint64_t bottom = (static_cast<uint64_t>(d0) & LOW_MASK) + (static_cast<uint64_t>(d2 >> 42) * 5);

        sum_[0] = bottom & LOW_MASK;
        sum_[1] = (static_cast<uint64_t>(d1) & LOW_MASK) + (bottom >> 44);
        sum_[2] = static_cast<uint64_t>(d2) & TOP_MASK;
    }

    poly1305 &poly1305::update(byte_view data) noexcept
    {
        if (held_ != 0)
        {
            const size_t room = BLOCK_SIZE - held_;

            byte_region(block_).subregion(held_).put(data);

            if (data.length() < room)
            {
                held_ += data.length();
                return *this;
            }

            add_block(block_, BLOCK_END_BIT);
            held_ = 0;
            data = data.subview(room);
        }

        for (; data.length() >= BLOCK_SIZE; data = data.subview(BLOCK_SIZE))
        {
            add_block(data.first(BLOCK_SIZE), BLOCK_END_BIT);
        }

        byte_region(block_).put(data);
        held_ = data.length();

        return *this;
    }

    poly1305_tag poly1305::finish() noexcept
    {
        if (held_ != 0)
        {
            block_[held_] = 1;

            for (size_t i = held_ + 1; i < BLOCK_SIZE; i++)
            {
                block_[i] = 0;
            }

            add_block(block_, 0);
            held_ = 0;
        }

        uint64_t h0 = sum_[0];
        uint64_t h1 = sum_[1];
        uint64_t h2 = sum_[2];

        for (uint32_t pass = 0; pass < 2; pass++)
        {
            h2 += h1 >> 44;
            h1 &= LOW_MASK;
            h0 += (h2 >> 42) * 5;
            h2 &= TOP_MASK;
            h1 += h0 >> 44;
            h0 &= LOW_MASK;
        }

        //  Less 2^130 - 5, when that doesn't go below zero.

        uint64_t g0 = h0 + 5;
        uint64_t g1 = h1 + (g0 >> 44);
        const uint64_t g2 = h2 + (g1 >> 44);
        const uint64_t keep = detail::mask_from_bit((g2 >> 42) & 1);

        g0 &= LOW_MASK;
        g1 &= LOW_MASK;

        h0 ^= keep & (h0 ^ g0);
        h1 ^= keep & (h1 ^ g1);
        h2 ^= keep & (h2 ^ (g2 & TOP_MASK));

        const uint128_t low = static_cast<uint128_t>(h0 | (h1 << 44)) + mask_[0];
        const uint64_t high = ((h1 >> 20) | (h2 << 24)) + mask_[1] + static_cast<uint64_t>(low >> 64);

        poly1305_tag::array_type tag;

        for (size_t i = 0; i < 8; i++)
        {
            tag[i] = static_cast<uint8_t>(static_cast<uint64_t>(low) >> (8 * i));
            tag[8 + i] = static_cast<uint8_t>(high >> (8 * i));
        }

        return poly1305_tag(tag);
    }
} // namespace minimalcrypto
