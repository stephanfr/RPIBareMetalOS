// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <string.h>

#include <bytes>
#include <optional>

#include <minimaltcpip.h>

#include "uapi/network.h"

//  Addresses between minimaltcpip's types and the network channel's (uapi/network.h).

template <size_t N>
inline void Put(const minimaltcpip::ipv4_address &address, uint8_t (&bytes)[N])
{
    static_assert(N >= 4);

    for (size_t i = 0; i < 4; i++)
    {
        bytes[i] = static_cast<uint8_t>(address.value() >> (24 - 8 * i));
    }
}

inline void Put(const minimaltcpip::ipv6_address &address, uint8_t (&bytes)[16])
{
    memcpy(bytes, address.bytes().data(), sizeof(bytes));
}

inline void Put(const minimaltcpip::mac_address &address, uint8_t (&bytes)[6])
{
    memcpy(bytes, address.bytes().data(), sizeof(bytes));
}

inline NetworkAddress AddressOf(const minimaltcpip::ip_address &address, uint16_t port)
{
    NetworkAddress result = {.family = NETWORK_IPV4, .port = port, .bytes = {}};

    if (const auto ipv6 = address.as_ipv6(); ipv6)
    {
        result.family = NETWORK_IPV6;
        Put(*ipv6, result.bytes);
    }
    else
    {
        Put(*address.as_ipv4(), result.bytes);
    }

    return result;
}

//  The first four of 'bytes'.

template <size_t N>
inline minimaltcpip::ipv4_address Ipv4From(const uint8_t (&bytes)[N])
{
    static_assert(N >= 4);

    return minimaltcpip::ipv4_address(minstd::byte_view(bytes).be32(0));
}

inline minimaltcpip::ipv6_address Ipv6From(const uint8_t (&bytes)[16])
{
    return minimaltcpip::ipv6_address(minstd::byte_view(bytes));
}

//  Nothing if it is of neither family.

inline minstd::optional<minimaltcpip::ip_address> AddressFrom(const NetworkAddress &address)
{
    if (address.family == NETWORK_IPV4)
    {
        return minimaltcpip::ip_address(Ipv4From(address.bytes));
    }

    if (address.family == NETWORK_IPV6)
    {
        return minimaltcpip::ip_address(Ipv6From(address.bytes));
    }

    return minstd::nullopt;
}
