// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

class Deadline
{
public:
    explicit Deadline(uint32_t milliseconds_from_now)
        : ticks_(Now() + ((TicksPerSecond() * milliseconds_from_now) / 1000))
    {
    }

    bool Passed() const
    {
        return Now() >= ticks_;
    }

private:
    const uint64_t ticks_;

    static uint64_t Now()
    {
        uint64_t ticks;

        __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));

        return ticks;
    }

    static uint64_t TicksPerSecond()
    {
        uint64_t frequency;

        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

        return frequency;
    }
};
