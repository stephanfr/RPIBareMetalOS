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
    using chacha20_key = secret_bytes<32, struct chacha20_key_purpose>;
    using chacha20_nonce = public_bytes<12, struct chacha20_nonce_purpose>;

    //  The ChaCha20 cipher (RFC 8439) from its 'counter'th 64-byte block on, for 256 GB of one nonce at most:
    //
    //      chacha20(key, nonce).apply(packet);         //  encrypts, or decrypts, in place
    //
    //      A nonce used twice with a key gives both messages away.  It protects nothing from being changed: see poly1305.
    //      A 64-bit nonce, as SSH uses, goes in the last 8 bytes, after 4 zeros.

    class chacha20
    {
    public:
        static constexpr size_t BLOCK_SIZE = 64;

        chacha20(const chacha20_key &key, const chacha20_nonce &nonce, uint32_t counter = 0) noexcept;
        ~chacha20();

        chacha20(const chacha20 &) = delete;
        chacha20 &operator=(const chacha20 &) = delete;

        //  Each call goes on from where the last one ended.

        void apply(byte_region bytes) noexcept;

        //  The next bytes of the key stream itself, as a poly1305_key is made of them.

        template <typename SECRET>
        SECRET next() noexcept
        {
            minstd::array<uint8_t, SECRET::SIZE> bytes{};

            apply(byte_region(bytes));

            SECRET secret(bytes);

            wipe(bytes);

            return secret;
        }

    private:
        static constexpr size_t WORDS = 16;

        void next_block() noexcept;

        minstd::array<uint32_t, WORDS> state_;
        minstd::array<uint8_t, BLOCK_SIZE> block_;
        size_t used_ = BLOCK_SIZE;
    };
} // namespace minimalcrypto
