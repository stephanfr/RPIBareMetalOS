// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ipv4_address.h"

//  IPv4 headers (RFC 791).  Options are accepted and skipped; nothing sent carries them.

constexpr size_t IPV4_HEADER_SIZE = 20;
constexpr size_t IPV4_MAX_HEADER_SIZE = 60;

constexpr uint8_t IP_PROTOCOL_ICMP = 1;
constexpr uint8_t IP_PROTOCOL_UDP = 17;

constexpr uint8_t IPV4_DEFAULT_TTL = 64;

struct IPv4Header
{
    uint32_t header_length;
    uint32_t total_length;
    uint16_t identification;
    uint16_t fragment;          //  flags and offset, as on the wire
    uint8_t ttl;
    uint8_t protocol;
    IPv4Address source;
    IPv4Address destination;

    bool IsFragment() const
    {
        return (fragment & 0x3FFF) != 0; //  more-fragments, or an offset
    }
};

typedef enum class IPv4ParseResult : uint32_t
{
    SUCCESS = 0,
    TOO_SHORT,
    BAD_VERSION,
    BAD_HEADER_LENGTH,
    BAD_TOTAL_LENGTH,   //  shorter than the header, or longer than the data
    BAD_CHECKSUM,
} IPv4ParseResult;

//  The header at 'data'.  Its payload is the total_length - header_length bytes after the header; anything past
//      total_length is link padding.

IPv4ParseResult ParseIPv4Header(const uint8_t *data, size_t length, IPv4Header &header);

//  An IPV4_HEADER_SIZE header with don't-fragment set and its checksum.

void WriteIPv4Header(uint8_t *data, uint8_t protocol, IPv4Address source, IPv4Address destination, size_t payload_length,
                     uint16_t identification, uint8_t ttl);

const char *ToString(IPv4ParseResult result);
