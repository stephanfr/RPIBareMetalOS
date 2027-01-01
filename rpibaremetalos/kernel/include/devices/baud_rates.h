// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <chrono>

typedef enum class BaudRates : uint32_t
{
    BAUD_RATE_300    = 300,
    BAUD_RATE_1200   = 1200,
    BAUD_RATE_2400   = 2400,
    BAUD_RATE_4800   = 4800,
    BAUD_RATE_9600   = 9600,
    BAUD_RATE_14400  = 14400,
    BAUD_RATE_19200  = 19200,
    BAUD_RATE_38400  = 38400,
    BAUD_RATE_57600  = 57600,
    BAUD_RATE_115200 = 115200
} BaudRates;

constexpr BaudRates DEFAULT_BAUD_RATE = BaudRates::BAUD_RATE_115200;

//  How long a line at 'bits_per_second', 8N1, takes to send 'characters'.  Zero for a device without a line speed (0).

constexpr minstd::chrono::microseconds TimeToTransmit(uint32_t characters, uint32_t bits_per_second)
{
    constexpr int64_t BITS_PER_CHARACTER = 10;

    return minstd::chrono::microseconds((bits_per_second == 0) ? 0 : (characters * BITS_PER_CHARACTER * 1000000) / bits_per_second);
}
