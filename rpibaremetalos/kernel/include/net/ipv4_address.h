// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/net_bytes.h"

//  An IPv4 address, held in host order: 10.0.2.15 is 0x0A00020F.

class IPv4Address
{
public:
    static constexpr size_t STRING_BUFFER_SIZE = 16; //  "255.255.255.255" and its null

    typedef char ToStringBuffer[STRING_BUFFER_SIZE];

    constexpr IPv4Address()
        : value_(0)
    {
    }

    constexpr explicit IPv4Address(uint32_t value)
        : value_(value)
    {
    }

    constexpr IPv4Address(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
        : value_((static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(c) << 8) | d)
    {
    }

    static constexpr IPv4Address Broadcast()
    {
        return IPv4Address(0xFFFFFFFFU);
    }

    static constexpr IPv4Address Netmask(uint32_t prefix_length)
    {
        return IPv4Address((prefix_length == 0) ? 0 : (prefix_length >= 32) ? 0xFFFFFFFFU : ~((1U << (32 - prefix_length)) - 1));
    }

    static IPv4Address Load(const uint8_t *at)
    {
        return IPv4Address(LoadBE32(at));
    }

    void Store(uint8_t *at) const
    {
        StoreBE32(at, value_);
    }

    //  Dotted decimal, exactly four parts of 0-255 with nothing after them.

    static bool FromString(const char *text, IPv4Address &address);

    //  "a.b.c.d/n" with n of 0-32.

    static bool FromPrefixString(const char *text, IPv4Address &address, uint32_t &prefix_length);

    constexpr uint32_t Value() const
    {
        return value_;
    }

    constexpr bool IsUnspecified() const
    {
        return value_ == 0;
    }

    constexpr bool IsBroadcast() const
    {
        return value_ == 0xFFFFFFFFU;
    }

    constexpr bool IsMulticast() const
    {
        return (value_ >> 28) == 0xE;
    }

    constexpr bool InSubnet(IPv4Address network, uint32_t prefix_length) const
    {
        return ((value_ ^ network.value_) & Netmask(prefix_length).value_) == 0;
    }

    constexpr IPv4Address SubnetBroadcast(uint32_t prefix_length) const
    {
        return IPv4Address(value_ | ~Netmask(prefix_length).value_);
    }

    constexpr bool operator==(const IPv4Address &other) const
    {
        return value_ == other.value_;
    }

    char *ToString(ToStringBuffer buffer) const;

private:
    uint32_t value_;
};
