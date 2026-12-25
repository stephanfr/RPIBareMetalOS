// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <array>

#include "bytes.h"
#include "chacha20.h"
#include "secret_bytes.h"

namespace minimalcrypto
{
    using random_seed = secret_bytes<32, struct random_seed_purpose>;

    //  Random numbers fit for keys, as long as the seed is one nobody can guess: hash it from a hardware source, never from a
    //      clock or a serial number.  The same seed gives the same numbers.  Single-threaded.
    //
    //      Each ChaCha20 key makes one pool of numbers, the first of which are the next key, and each number is wiped as it is
    //      given, so what is in memory doesn't show the numbers given before.

    class random_generator
    {
    public:
        explicit random_generator(const random_seed &seed) noexcept;
        ~random_generator();

        random_generator(const random_generator &) = delete;
        random_generator &operator=(const random_generator &) = delete;

        void fill(byte_region bytes) noexcept;

        //  A new secret_bytes or public_bytes.

        template <typename BYTES>
        BYTES next() noexcept
        {
            minstd::array<uint8_t, BYTES::SIZE> bytes;

            fill(byte_region(bytes));

            BYTES result(bytes);

            wipe(bytes);

            return result;
        }

        //  Mixes in more, so numbers from here on can't be guessed without both this and what came before.

        void reseed(const random_seed &seed) noexcept;

    private:
        static constexpr size_t POOL_SIZE = 256;

        void refill() noexcept;

        chacha20_key key_;
        minstd::array<uint8_t, POOL_SIZE> pool_;
        size_t used_ = POOL_SIZE;
    };
} // namespace minimalcrypto
