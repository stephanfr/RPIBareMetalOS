// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <array>

#include "bytes.h"
#include "field25519.h"
#include "secret_bytes.h"
#include "sha2.h"

namespace minimalcrypto::detail
{
    using scalar_words = minstd::array<uint64_t, 4>;
    using wide_scalar_words = minstd::array<uint64_t, 8>;

    //  The order of the base point: 2^252 + 27742317777372353535851937790883648493.

    inline constexpr scalar_words GROUP_ORDER = {0x5812631a5cf5d3edull, 0x14def9dea2f79cd6ull, 0, 0x1000000000000000ull};

    //  'words' less the group order in 'difference', and 1 when it was already below it, else 0.

    inline uint64_t subtract_order(const scalar_words &words, scalar_words &difference) noexcept
    {
        uint64_t borrow = 0;

        for (size_t i = 0; i < words.size(); i++)
        {
            const uint128_t result = (static_cast<uint128_t>(words[i]) - GROUP_ORDER[i]) - borrow;

            difference[i] = static_cast<uint64_t>(result);
            borrow = static_cast<uint64_t>(result >> 64) & 1;
        }

        return borrow;
    }

    //  Mod the group order, by binary long division that subtracts every time and then keeps or drops the result, so it
    //      doesn't depend on the value.

    inline void reduce(const wide_scalar_words &wide, scalar_words &result) noexcept
    {
        result.fill(0);

        for (size_t bit = 512; bit-- > 0;)
        {
            scalar_words difference;

            result[3] = (result[3] << 1) | (result[2] >> 63);
            result[2] = (result[2] << 1) | (result[1] >> 63);
            result[1] = (result[1] << 1) | (result[0] >> 63);
            result[0] = (result[0] << 1) | ((wide[bit / 64] >> (bit % 64)) & 1);

            const uint64_t keep = mask_from_bit(1 ^ subtract_order(result, difference));

            for (size_t i = 0; i < result.size(); i++)
            {
                result[i] ^= keep & (result[i] ^ difference[i]);
            }
        }
    }

    inline void reduce_digest(byte_view digest, scalar_words &result) noexcept
    {
        wide_scalar_words wide;

        for (size_t i = 0; i < wide.size(); i++)
        {
            wide[i] = digest.le64(8 * i);
        }

        reduce(wide, result);
        wipe(wide);
    }

    //  A multiplier anyone may see.  Only this kind has a bit() to branch on.

    class public_scalar
    {
    public:
        static constexpr size_t BITS = 253;

        //  Little-endian.  It is used only if is_reduced().

        explicit public_scalar(byte_view bytes) noexcept
        {
            for (size_t i = 0; i < words_.size(); i++)
            {
                words_[i] = bytes.le64(8 * i);
            }
        }

        explicit public_scalar(const sha512::digest_type &digest) noexcept
        {
            reduce_digest(digest, words_);
        }

        bool is_reduced() const noexcept
        {
            scalar_words difference;

            return subtract_order(words_, difference) == 1;
        }

        bool bit(size_t index) const noexcept
        {
            return ((words_[index / 64] >> (index % 64)) & 1) != 0;
        }

        const scalar_words &words() const noexcept
        {
            return words_;
        }

    private:
        scalar_words words_;
    };

    //  A multiplier only its holder may know.  It gives its bits as masks, which can't be branched on by mistake, and is wiped
    //      when it is destroyed.

    class secret_scalar
    {
    public:
        static constexpr size_t BITS = 255;

        //  Below 2^255.

        explicit secret_scalar(byte_view bytes) noexcept
        {
            for (size_t i = 0; i < words_.size(); i++)
            {
                words_[i] = bytes.le64(8 * i);
            }
        }

        explicit secret_scalar(const sha512::secret_digest_type &digest) noexcept
        {
            reduce_digest(digest.expose(), words_);
        }

        secret_scalar(const secret_scalar &) = delete;
        secret_scalar &operator=(const secret_scalar &) = delete;

        ~secret_scalar()
        {
            wipe(words_);
        }

        uint64_t bit_mask(size_t index) const noexcept
        {
            return mask_from_bit((words_[index / 64] >> (index % 64)) & 1);
        }

        //  (*this + a b) mod the group order, which a signature makes public.

        minstd::array<uint8_t, 32> plus_product(const public_scalar &a, const secret_scalar &b) const noexcept;

    private:
        scalar_words words_;
    };

    inline minstd::array<uint8_t, 32> secret_scalar::plus_product(const public_scalar &a, const secret_scalar &b) const noexcept
    {
        wide_scalar_words wide{};

        for (size_t i = 0; i < words_.size(); i++)
        {
            wide[i] = words_[i];
        }

        for (size_t i = 0; i < words_.size(); i++)
        {
            uint64_t carry = 0;

            for (size_t j = 0; j < words_.size(); j++)
            {
                const uint128_t sum = (static_cast<uint128_t>(a.words()[i]) * b.words_[j]) + wide[i + j] + carry;

                wide[i + j] = static_cast<uint64_t>(sum);
                carry = static_cast<uint64_t>(sum >> 64);
            }

            wide[i + words_.size()] = carry;
        }

        scalar_words result;

        reduce(wide, result);
        wipe(wide);

        minstd::array<uint8_t, 32> bytes;

        for (size_t i = 0; i < bytes.size(); i++)
        {
            bytes[i] = static_cast<uint8_t>(result[i / 8] >> (8 * (i % 8)));
        }

        return bytes;
    }
} // namespace minimalcrypto::detail
