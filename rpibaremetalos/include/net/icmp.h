// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ipv4_address.h"

//  ICMP for IPv4 (RFC 792): echo, and the errors that answer one.

constexpr size_t ICMP_HEADER_SIZE = 8;

constexpr uint8_t ICMP_ECHO_REPLY = 0;
constexpr uint8_t ICMP_DESTINATION_UNREACHABLE = 3;
constexpr uint8_t ICMP_ECHO_REQUEST = 8;
constexpr uint8_t ICMP_TIME_EXCEEDED = 11;

struct IcmpMessage
{
    uint8_t type;
    uint8_t code;
    uint16_t identifier;        //  echo only
    uint16_t sequence;          //  echo only
    const uint8_t *data;        //  the bytes after the 8-byte header
    size_t data_length;
};

//  False if shorter than the header or the checksum is wrong.

bool ParseIcmpMessage(const uint8_t *data, size_t length, IcmpMessage &message);

//  An echo request or reply with 'payload' at 'data'; its length.  'payload' may already be in place.

size_t WriteIcmpEcho(uint8_t *data, uint8_t type, uint16_t identifier, uint16_t sequence, const uint8_t *payload, size_t payload_length);

//  What an error message quotes: the original datagram's addresses and, for an echo, its identifier and sequence.

struct IcmpQuote
{
    IPv4Address source;
    IPv4Address destination;
    uint8_t protocol;
    bool echo_request;
    uint16_t identifier;
    uint16_t sequence;
};

//  The quote in an error message's data: the original IP header and at least 8 bytes of what it carried.

bool ParseIcmpQuote(const uint8_t *data, size_t length, IcmpQuote &quote);
