// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <array>

#include "bytes.h"
#include "secret_bytes.h"

namespace minimalcrypto
{
    struct sha256_parameters
    {
        using word_type = uint32_t;

        static constexpr size_t DIGEST_SIZE = 32;
        static constexpr size_t ROUNDS = 64;
    };

    struct sha512_parameters
    {
        using word_type = uint64_t;

        static constexpr size_t DIGEST_SIZE = 64;
        static constexpr size_t ROUNDS = 80;
    };

    //  SHA-2 (FIPS 180-4) of a message in pieces of any size:
    //
    //      const sha512::digest_type digest = sha512().update(header).update(body).finish();
    //
    //      It takes as long for any message of the same length, and wipes what it knows of it.

    template <typename PARAMETERS>
    class sha2
    {
    private:
        using word_type = typename PARAMETERS::word_type;

        static constexpr size_t STATE_WORDS = 8;
        static constexpr size_t BLOCK_WORDS = 16;

    public:
        static constexpr size_t BLOCK_SIZE = BLOCK_WORDS * sizeof(word_type);
        static constexpr size_t DIGEST_SIZE = PARAMETERS::DIGEST_SIZE;

        using digest_type = public_bytes<DIGEST_SIZE, sha2>;
        using secret_digest_type = secret_bytes<DIGEST_SIZE, sha2>;

        sha2() noexcept;
        ~sha2();

        sha2(const sha2 &) = delete;
        sha2 &operator=(const sha2 &) = delete;

        sha2 &update(byte_view data) noexcept;

        //  Either one leaves the hash ready for another message.

        digest_type finish() noexcept;
        secret_digest_type finish_secret() noexcept;

    private:
        void restart() noexcept;
        void hash_block(byte_view block) noexcept;
        void pad() noexcept;
        minstd::array<uint8_t, DIGEST_SIZE> digest_bytes() const noexcept;

        minstd::array<word_type, STATE_WORDS> state_;
        uint64_t length_;
        minstd::array<uint8_t, BLOCK_SIZE> block_;
    };

    using sha256 = sha2<sha256_parameters>;
    using sha512 = sha2<sha512_parameters>;

    extern template class sha2<sha256_parameters>;
    extern template class sha2<sha512_parameters>;
} // namespace minimalcrypto
