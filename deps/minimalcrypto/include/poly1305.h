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
    using poly1305_key = secret_bytes<32, struct poly1305_key_purpose>;
    using poly1305_tag = public_bytes<16, struct poly1305_tag_purpose>;

    //  The Poly1305 authenticator (RFC 8439) of a message in pieces of any size.  A key is for one message only: two tags of
    //      one key give it away.
    //
    //      if (poly1305(one_time_key).update(packet).finish() == received_tag) { ... }

    class poly1305
    {
    public:
        static constexpr size_t BLOCK_SIZE = 16;

        explicit poly1305(const poly1305_key &one_time_key) noexcept;
        ~poly1305();

        poly1305(const poly1305 &) = delete;
        poly1305 &operator=(const poly1305 &) = delete;

        poly1305 &update(byte_view data) noexcept;

        //  Leaves the authenticator spent.

        poly1305_tag finish() noexcept;

    private:
        //  Numbers mod 2^130 - 5, as limbs of 44, 44 and 42 bits.

        using limbs = minstd::array<uint64_t, 3>;

        void add_block(byte_view block, uint64_t top_bit) noexcept;

        limbs multiplier_;
        limbs sum_{};
        minstd::array<uint64_t, 2> mask_;
        minstd::array<uint8_t, BLOCK_SIZE> block_{};
        size_t held_ = 0;
    };
} // namespace minimalcrypto
