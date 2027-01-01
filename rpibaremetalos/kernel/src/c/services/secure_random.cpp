// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/secure_random.h"

#include <optional>

#include <random_generator.h>
#include <sha2.h>

#include "devices/physical_timer.h"
#include "synchronization.h"

namespace
{
    constexpr uint32_t SOURCE_WORDS = 16;       //  twice the seed's size, in case the source's bits aren't all random

    SpinLock generator_lock;
    minstd::optional<minimalcrypto::random_generator> generator;
}

void SeedSecureRandom(minstd::random_device &source)
{
    minimalcrypto::sha256 hash;

    for (uint32_t i = 0; i < SOURCE_WORDS; i++)
    {
        minstd::byte_buffer<sizeof(uint32_t)> word;

        word.append_be32(source());
        hash.update(word.view());
    }

    //  Not a secret, but a source that is stuck then still gives other numbers at each boot.

    minstd::byte_buffer<sizeof(uint64_t)> ticks;
    const uint64_t now = PhysicalTimer::CurrentTicks();

    ticks.append_be32(static_cast<uint32_t>(now >> 32));
    ticks.append_be32(static_cast<uint32_t>(now));
    hash.update(ticks.view());

    generator.emplace(minimalcrypto::random_seed(hash.finish_secret()));
}

void SecureRandom(minstd::byte_region bytes)
{
    InterruptLockGuard guard(generator_lock);

    generator->fill(bytes);
}
