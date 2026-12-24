// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <string_view>

#include "devices/baud_rates.h"

typedef enum class ConsolePort : uint32_t
{
    UART0 = 0,
    UART1,
    UNKNOWN
} ConsolePort;

//  The command line's console=PORT[,SPEED].  The console always has a usable speed: one that can't be used, 9600 to
//      115200 being accepted, leaves the default and sets speed_refused_.

struct ConsoleSetting
{
    ConsolePort port_ = ConsolePort::UART0;
    BaudRates baud_rate_ = DEFAULT_BAUD_RATE;
    bool speed_refused_ = false;
};

ConsoleSetting ParseConsoleSetting(minstd::string_view setting);
