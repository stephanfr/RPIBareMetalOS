// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "sha2.h"

namespace minimalcrypto
{
    namespace detail
    {
        //  A rotation by each of the first two, xored with a rotation, or in the message schedule a shift, by the third.

        struct sha2_amounts
        {
            uint32_t first_;
            uint32_t second_;
            uint32_t third_;
        };

        //  Specialized for each hash beside its instantiation.

        template <typename PARAMETERS>
        struct sha2_tables;

        template <typename WORD>
        constexpr WORD rotate_right(WORD value, uint32_t amount) noexcept
        {
            return static_cast<WORD>((value >> amount) | (value << ((8 * sizeof(WORD)) - amount)));
        }

        template <typename WORD>
        constexpr WORD rotations(WORD value, const sha2_amounts &by) noexcept
        {
            return rotate_right(value, by.first_) ^ rotate_right(value, by.second_) ^ rotate_right(value, by.third_);
        }

        template <typename WORD>
        constexpr WORD schedule(WORD value, const sha2_amounts &by) noexcept
        {
            return rotate_right(value, by.first_) ^ rotate_right(value, by.second_) ^ (value >> by.third_);
        }
    } // namespace detail

    template <typename PARAMETERS>
    sha2<PARAMETERS>::sha2() noexcept
    {
        restart();
    }

    template <typename PARAMETERS>
    sha2<PARAMETERS>::~sha2()
    {
        wipe(state_);
        wipe(block_);
    }

    template <typename PARAMETERS>
    void sha2<PARAMETERS>::restart() noexcept
    {
        for (size_t i = 0; i < STATE_WORDS; i++)
        {
            state_[i] = detail::sha2_tables<PARAMETERS>::INITIAL_STATE[i];
        }

        length_ = 0;
        wipe(block_);
    }

    template <typename PARAMETERS>
    void sha2<PARAMETERS>::hash_block(byte_view block) noexcept
    {
        using tables = detail::sha2_tables<PARAMETERS>;

        minstd::array<word_type, BLOCK_WORDS> message;

        for (size_t i = 0; i < BLOCK_WORDS; i++)
        {
            if constexpr (sizeof(word_type) == 8)
            {
                message[i] = block.be64(8 * i);
            }
            else
            {
                message[i] = block.be32(4 * i);
            }
        }

        word_type a = state_[0];
        word_type b = state_[1];
        word_type c = state_[2];
        word_type d = state_[3];
        word_type e = state_[4];
        word_type f = state_[5];
        word_type g = state_[6];
        word_type h = state_[7];

        for (size_t round = 0; round < PARAMETERS::ROUNDS; round++)
        {
            word_type &word = message[round % BLOCK_WORDS];

            if (round >= BLOCK_WORDS)
            {
                word += detail::schedule(message[(round - 15) % BLOCK_WORDS], tables::SMALL_SIGMA_0) + message[(round - 7) % BLOCK_WORDS] +
                        detail::schedule(message[(round - 2) % BLOCK_WORDS], tables::SMALL_SIGMA_1);
            }

            const word_type first = h + detail::rotations(e, tables::BIG_SIGMA_1) + ((e & f) ^ (~e & g)) + tables::ROUND_CONSTANTS[round] + word;
            const word_type second = detail::rotations(a, tables::BIG_SIGMA_0) + ((a & b) ^ (a & c) ^ (b & c));

            h = g;
            g = f;
            f = e;
            e = d + first;
            d = c;
            c = b;
            b = a;
            a = first + second;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;

        wipe(message);
    }

    template <typename PARAMETERS>
    sha2<PARAMETERS> &sha2<PARAMETERS>::update(byte_view data) noexcept
    {
        const size_t held = length_ % BLOCK_SIZE;

        length_ += data.length();

        if (held != 0)
        {
            const size_t room = BLOCK_SIZE - held;

            byte_region(block_).subregion(held).put(data);

            if (data.length() < room)
            {
                return *this;
            }

            hash_block(block_);
            data = data.subview(room);
        }

        for (; data.length() >= BLOCK_SIZE; data = data.subview(BLOCK_SIZE))
        {
            hash_block(data.first(BLOCK_SIZE));
        }

        byte_region(block_).put(data);

        return *this;
    }

    //  A one bit, zeros, and the message's length in bits, twice a word long.

    template <typename PARAMETERS>
    void sha2<PARAMETERS>::pad() noexcept
    {
        constexpr size_t LENGTH_OFFSET = BLOCK_SIZE - (2 * sizeof(word_type));

        size_t used = length_ % BLOCK_SIZE;

        block_[used++] = 0x80;

        if (used > LENGTH_OFFSET)
        {
            while (used < BLOCK_SIZE)
            {
                block_[used++] = 0;
            }

            hash_block(block_);
            used = 0;
        }

        while (used < BLOCK_SIZE - sizeof(length_))
        {
            block_[used++] = 0;
        }

        //  Only SHA-512's length field reaches past 64 bits.

        if constexpr (sizeof(word_type) == 8)
        {
            block_[used - 1] = static_cast<uint8_t>(length_ >> 61);
        }

        for (uint32_t shift = 64; shift > 0; shift -= 8)
        {
            block_[used++] = static_cast<uint8_t>((length_ << 3) >> (shift - 8));
        }

        hash_block(block_);
    }

    template <typename PARAMETERS>
    minstd::array<uint8_t, sha2<PARAMETERS>::DIGEST_SIZE> sha2<PARAMETERS>::digest_bytes() const noexcept
    {
        minstd::array<uint8_t, DIGEST_SIZE> bytes;

        for (size_t i = 0; i < DIGEST_SIZE; i++)
        {
            const size_t shift = 8 * (sizeof(word_type) - 1 - (i % sizeof(word_type)));

            bytes[i] = static_cast<uint8_t>(state_[i / sizeof(word_type)] >> shift);
        }

        return bytes;
    }

    template <typename PARAMETERS>
    typename sha2<PARAMETERS>::digest_type sha2<PARAMETERS>::finish() noexcept
    {
        pad();

        const digest_type digest(digest_bytes());

        restart();

        return digest;
    }

    template <typename PARAMETERS>
    typename sha2<PARAMETERS>::secret_digest_type sha2<PARAMETERS>::finish_secret() noexcept
    {
        pad();

        minstd::array<uint8_t, DIGEST_SIZE> bytes = digest_bytes();
        secret_digest_type digest(bytes);

        wipe(bytes);
        restart();

        return digest;
    }
} // namespace minimalcrypto
