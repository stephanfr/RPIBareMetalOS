// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "chacha20.h"

#include <algorithm>

namespace minimalcrypto
{
    namespace
    {
        constexpr uint32_t DOUBLE_ROUNDS = 10;
        constexpr size_t COUNTER_WORD = 12;

        constexpr uint32_t rotate_left(uint32_t value, uint32_t amount) noexcept
        {
            return (value << amount) | (value >> (32 - amount));
        }

        inline void quarter_round(uint32_t &a, uint32_t &b, uint32_t &c, uint32_t &d) noexcept
        {
            a += b;
            d = rotate_left(d ^ a, 16);
            c += d;
            b = rotate_left(b ^ c, 12);
            a += b;
            d = rotate_left(d ^ a, 8);
            c += d;
            b = rotate_left(b ^ c, 7);
        }
    } // namespace

    chacha20::chacha20(const chacha20_key &key, const chacha20_nonce &nonce, uint32_t counter) noexcept
        : state_{0x61707865u, 0x3320646Eu, 0x79622D32u, 0x6B206574u}        //  "expand 32-byte k"
    {
        for (size_t i = 0; i < 8; i++)
        {
            state_[4 + i] = key.expose().le32(4 * i);
        }

        state_[COUNTER_WORD] = counter;

        for (size_t i = 0; i < 3; i++)
        {
            state_[COUNTER_WORD + 1 + i] = nonce.view().le32(4 * i);
        }
    }

    chacha20::~chacha20()
    {
        wipe(state_);
        wipe(block_);
    }

    void chacha20::next_block() noexcept
    {
        minstd::array<uint32_t, WORDS> x;

        for (size_t i = 0; i < WORDS; i++)
        {
            x[i] = state_[i];
        }

        for (uint32_t round = 0; round < DOUBLE_ROUNDS; round++)
        {
            quarter_round(x[0], x[4], x[8], x[12]);
            quarter_round(x[1], x[5], x[9], x[13]);
            quarter_round(x[2], x[6], x[10], x[14]);
            quarter_round(x[3], x[7], x[11], x[15]);

            quarter_round(x[0], x[5], x[10], x[15]);
            quarter_round(x[1], x[6], x[11], x[12]);
            quarter_round(x[2], x[7], x[8], x[13]);
            quarter_round(x[3], x[4], x[9], x[14]);
        }

        for (size_t i = 0; i < WORDS; i++)
        {
            const uint32_t word = x[i] + state_[i];

            block_[4 * i] = static_cast<uint8_t>(word);
            block_[(4 * i) + 1] = static_cast<uint8_t>(word >> 8);
            block_[(4 * i) + 2] = static_cast<uint8_t>(word >> 16);
            block_[(4 * i) + 3] = static_cast<uint8_t>(word >> 24);
        }

        state_[COUNTER_WORD]++;
        used_ = 0;
        wipe(x);
    }

    void chacha20::apply(byte_region bytes) noexcept
    {
        while (bytes.length() > 0)
        {
            if (used_ == BLOCK_SIZE)
            {
                next_block();
            }

            const size_t count = minstd::min(bytes.length(), BLOCK_SIZE - used_);

            bytes.exclusive_or(byte_view(block_).subview(used_, count));
            bytes = bytes.subregion(count);
            used_ += count;
        }
    }
} // namespace minimalcrypto
