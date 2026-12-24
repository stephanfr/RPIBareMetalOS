// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "platform/console_setting.h"

#include <charconv>
#include <optional>

namespace
{
    ConsolePort ParsePort(minstd::string_view port)
    {
        //  ttyS0 is Linux's spelling.

        if ((port == "ttys0") || (port == "ttyS0"))
        {
            return ConsolePort::UART0;
        }

        if ((port == "ttys1") || (port == "ttyS1"))
        {
            return ConsolePort::UART1;
        }

        return ConsolePort::UNKNOWN;
    }

    minstd::optional<BaudRates> ParseSpeed(minstd::string_view speed)
    {
        const char *const end = speed.data() + speed.size();
        uint32_t value = 0;

        const minstd::from_chars_result parsed = minstd::from_chars(speed.data(), end, value);

        if (!parsed || (parsed.ptr != end))
        {
            return minstd::nullopt;
        }

        switch (value)
        {
        case 9600:
        case 14400:
        case 19200:
        case 38400:
        case 57600:
        case 115200:
            return static_cast<BaudRates>(value);

        default:
            return minstd::nullopt;
        }
    }
}

ConsoleSetting ParseConsoleSetting(minstd::string_view setting)
{
    ConsoleSetting result;

    const size_t comma = setting.find(',');

    if (comma == minstd::string_view::npos)
    {
        result.port_ = ParsePort(setting);
        return result;
    }

    result.port_ = ParsePort(setting.substr(0, comma));

    const minstd::optional<BaudRates> speed = ParseSpeed(setting.substr(comma + 1));

    if (speed.has_value())
    {
        result.baud_rate_ = *speed;
    }
    else
    {
        result.speed_refused_ = true;
    }

    return result;
}
