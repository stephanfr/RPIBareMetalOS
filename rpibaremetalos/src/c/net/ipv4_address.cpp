// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/ipv4_address.h"

namespace
{
    //  A decimal of 0-'maximum' at 'text', at most three digits; the character after it, or null.

    const char *ParseDecimal(const char *text, uint32_t maximum, uint32_t &value)
    {
        uint32_t digits = 0;

        value = 0;

        while ((*text >= '0') && (*text <= '9'))
        {
            if (++digits > 3)
            {
                return nullptr;
            }

            value = value * 10 + static_cast<uint32_t>(*text - '0');
            text++;
        }

        return ((digits == 0) || (value > maximum)) ? nullptr : text;
    }

    const char *ParseDotted(const char *text, IPv4Address &address)
    {
        uint32_t value = 0;

        for (uint32_t part = 0; part < 4; part++)
        {
            uint32_t byte;

            if ((part > 0) && (*text++ != '.'))
            {
                return nullptr;
            }

            text = ParseDecimal(text, 255, byte);

            if (text == nullptr)
            {
                return nullptr;
            }

            value = (value << 8) | byte;
        }

        address = IPv4Address(value);

        return text;
    }

    char *AppendDecimal(char *at, uint32_t value)
    {
        if (value >= 100)
        {
            *at++ = static_cast<char>('0' + value / 100);
        }

        if (value >= 10)
        {
            *at++ = static_cast<char>('0' + (value / 10) % 10);
        }

        *at++ = static_cast<char>('0' + value % 10);

        return at;
    }
} // namespace

bool IPv4Address::FromString(const char *text, IPv4Address &address)
{
    IPv4Address parsed;

    if (text == nullptr)
    {
        return false;
    }

    const char *end = ParseDotted(text, parsed);

    if ((end == nullptr) || (*end != '\0'))
    {
        return false;
    }

    address = parsed;

    return true;
}

bool IPv4Address::FromPrefixString(const char *text, IPv4Address &address, uint32_t &prefix_length)
{
    IPv4Address parsed;
    uint32_t length;

    if (text == nullptr)
    {
        return false;
    }

    const char *end = ParseDotted(text, parsed);

    if ((end == nullptr) || (*end != '/'))
    {
        return false;
    }

    end = ParseDecimal(end + 1, 32, length);

    if ((end == nullptr) || (*end != '\0'))
    {
        return false;
    }

    address = parsed;
    prefix_length = length;

    return true;
}

char *IPv4Address::ToString(ToStringBuffer buffer) const
{
    char *at = buffer;

    for (int shift = 24; shift >= 0; shift -= 8)
    {
        at = AppendDecimal(at, (value_ >> shift) & 0xFF);

        if (shift > 0)
        {
            *at++ = '.';
        }
    }

    *at = '\0';

    return buffer;
}
