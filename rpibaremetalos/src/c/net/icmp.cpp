// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/icmp.h"

#include <string.h>

#include "net/ipv4.h"
#include "net/net_bytes.h"

bool ParseIcmpMessage(const uint8_t *data, size_t length, IcmpMessage &message)
{
    if ((length < ICMP_HEADER_SIZE) || (InternetChecksum(data, length) != 0))
    {
        return false;
    }

    message.type = data[0];
    message.code = data[1];
    message.identifier = LoadBE16(data + 4);
    message.sequence = LoadBE16(data + 6);
    message.data = data + ICMP_HEADER_SIZE;
    message.data_length = length - ICMP_HEADER_SIZE;

    return true;
}

size_t WriteIcmpEcho(uint8_t *data, uint8_t type, uint16_t identifier, uint16_t sequence, const uint8_t *payload, size_t payload_length)
{
    if ((payload_length > 0) && (payload != data + ICMP_HEADER_SIZE))
    {
        memmove(data + ICMP_HEADER_SIZE, payload, payload_length);
    }

    data[0] = type;
    data[1] = 0;
    StoreBE16(data + 2, 0);
    StoreBE16(data + 4, identifier);
    StoreBE16(data + 6, sequence);
    StoreBE16(data + 2, InternetChecksum(data, ICMP_HEADER_SIZE + payload_length));

    return ICMP_HEADER_SIZE + payload_length;
}

//  The quoted header isn't checked as a received one is: a router may have changed it on the way, and only its
//      fields are wanted.

bool ParseIcmpQuote(const uint8_t *data, size_t length, IcmpQuote &quote)
{
    if ((length < IPV4_HEADER_SIZE) || ((data[0] >> 4) != 4))
    {
        return false;
    }

    const size_t header_length = (data[0] & 0x0F) * 4U;

    if ((header_length < IPV4_HEADER_SIZE) || (length < header_length + ICMP_HEADER_SIZE))
    {
        return false;
    }

    const uint8_t *carried = data + header_length;

    quote.protocol = data[9];
    quote.source = IPv4Address::Load(data + 12);
    quote.destination = IPv4Address::Load(data + 16);
    quote.echo_request = (quote.protocol == IP_PROTOCOL_ICMP) && (carried[0] == ICMP_ECHO_REQUEST);
    quote.identifier = quote.echo_request ? LoadBE16(carried + 4) : 0;
    quote.sequence = quote.echo_request ? LoadBE16(carried + 6) : 0;

    return true;
}
