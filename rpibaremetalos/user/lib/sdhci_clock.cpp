// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "sdhci_clock.h"

namespace
{
    constexpr uint64_t MAX_POWER_OF_2_DIVIDER = 512;
    constexpr uint64_t MAX_DIVIDER = 1023;
} // namespace

uint32_t SdhciClock::Divider(uint32_t base_hz, uint32_t target_hz, bool any_divider)
{
    if ((base_hz <= target_hz) && (base_hz != 0))
    {
        return 0;
    }

    const uint64_t most = any_divider ? MAX_DIVIDER : MAX_POWER_OF_2_DIVIDER;
    const uint64_t twice_target = 2ull * target_hz;
    uint64_t divider = (twice_target == 0) ? most : (base_hz + twice_target - 1) / twice_target;

    if (divider == 0)
    {
        divider = 1;
    }

    if (divider > most)
    {
        divider = most;
    }

    if (any_divider)
    {
        return static_cast<uint32_t>(divider);
    }

    uint32_t power_of_2 = 1;

    while (power_of_2 < divider)
    {
        power_of_2 *= 2;
    }

    return power_of_2;
}

uint32_t SdhciClock::DividerField(uint32_t target_hz) const
{
    const uint32_t divider = Divider(base_hz_, target_hz, any_divider_);
    const uint32_t high = (divider & 0x300) >> 2;
    const uint32_t low = divider & 0xFF;

    return (low << 8) | high;
}

uint32_t SdhciClock::Hz(uint32_t target_hz) const
{
    const uint32_t divider = Divider(base_hz_, target_hz, any_divider_);

    return (divider == 0) ? base_hz_ : base_hz_ / (2 * divider);
}
