// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "random_generator.h"

#include <algorithm>

#include "sha2.h"

namespace minimalcrypto
{
    random_generator::random_generator(const random_seed &seed) noexcept
        : key_(seed)
    {
    }

    random_generator::~random_generator()
    {
        wipe(pool_);
    }

    //  Every key is used once, so the nonce needn't change.

    void random_generator::refill() noexcept
    {
        chacha20 stream(key_, chacha20_nonce({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));

        key_ = stream.next<chacha20_key>();
        wipe(pool_);
        stream.apply(byte_region(pool_));
        used_ = 0;
    }

    void random_generator::fill(byte_region bytes) noexcept
    {
        while (bytes.length() > 0)
        {
            if (used_ == POOL_SIZE)
            {
                refill();
            }

            const byte_region numbers = byte_region(pool_).subregion(used_, bytes.length());

            bytes.put(numbers.view());
            bytes = bytes.subregion(numbers.length());
            used_ += numbers.length();
            numbers.clear();
        }
    }

    void random_generator::reseed(const random_seed &seed) noexcept
    {
        key_ = chacha20_key(sha256().update(key_.expose()).update(seed.expose()).finish_secret());
        wipe(pool_);
        used_ = POOL_SIZE;
    }
} // namespace minimalcrypto
