// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  An SDHCI host's card clock: the base clock divided by twice a divider, or not at all for a divider of 0.  Pure
//      arithmetic, so the host tests compile it as it is.
//
//  Divider() is 0 when the base clock is no faster than the target, and otherwise the smallest divider that keeps
//      base / (2 * divider) at or below the target: any up to 1023 with 'any_divider' (SDHCI 3.0's divided clock
//      mode), else a power of two up to 512 (SDHCI 2.0).

class SdhciClock
{
public:
    SdhciClock(uint32_t base_hz, bool any_divider)
        : base_hz_(base_hz),
          any_divider_(any_divider)
    {
    }

    static uint32_t Divider(uint32_t base_hz, uint32_t target_hz, bool any_divider);

    //  The divider for 'target_hz' placed in CONTROL1's 10-bit field.

    uint32_t DividerField(uint32_t target_hz) const;

    //  The clock the divider for 'target_hz' gives.

    uint32_t Hz(uint32_t target_hz) const;

private:
    uint32_t base_hz_;
    bool any_divider_;
};
