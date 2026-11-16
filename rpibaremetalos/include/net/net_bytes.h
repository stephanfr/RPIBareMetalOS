// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

//  Network byte order (big-endian) loads and stores at any alignment, and the Internet checksum (RFC 1071).

inline uint16_t LoadBE16(const uint8_t *at)
{
    return static_cast<uint16_t>((at[0] << 8) | at[1]);
}

inline uint32_t LoadBE32(const uint8_t *at)
{
    return (static_cast<uint32_t>(at[0]) << 24) | (static_cast<uint32_t>(at[1]) << 16) | (static_cast<uint32_t>(at[2]) << 8) | at[3];
}

inline void StoreBE16(uint8_t *at, uint16_t value)
{
    at[0] = static_cast<uint8_t>(value >> 8);
    at[1] = static_cast<uint8_t>(value);
}

inline void StoreBE32(uint8_t *at, uint32_t value)
{
    at[0] = static_cast<uint8_t>(value >> 24);
    at[1] = static_cast<uint8_t>(value >> 16);
    at[2] = static_cast<uint8_t>(value >> 8);
    at[3] = static_cast<uint8_t>(value);
}

//  The one's-complement sum of 'data' added to 'sum', not yet folded: chain calls to cover a pseudo-header.

inline uint32_t ChecksumAdd(uint32_t sum, const uint8_t *data, size_t length)
{
    size_t i = 0;

    for (; i + 1 < length; i += 2)
    {
        sum += LoadBE16(data + i);
        sum = (sum & 0xFFFF) + (sum >> 16);
    }

    if (i < length)
    {
        sum += static_cast<uint32_t>(data[i]) << 8;
        sum = (sum & 0xFFFF) + (sum >> 16);
    }

    return sum;
}

//  The checksum to store, from a sum.  Over data that holds its own correct checksum, this is 0.

inline uint16_t ChecksumFinish(uint32_t sum)
{
    while ((sum >> 16) != 0)
    {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }

    return static_cast<uint16_t>(~sum);
}

inline uint16_t InternetChecksum(const uint8_t *data, size_t length)
{
    return ChecksumFinish(ChecksumAdd(0, data, length));
}
