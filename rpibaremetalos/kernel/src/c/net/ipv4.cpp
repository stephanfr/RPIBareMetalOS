// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/ipv4.h"

#include "net/net_bytes.h"

namespace
{
    constexpr uint16_t DONT_FRAGMENT = 0x4000;
} // namespace

IPv4ParseResult ParseIPv4Header(const uint8_t *data, size_t length, IPv4Header &header)
{
    if (length < IPV4_HEADER_SIZE)
    {
        return IPv4ParseResult::TOO_SHORT;
    }

    if ((data[0] >> 4) != 4)
    {
        return IPv4ParseResult::BAD_VERSION;
    }

    const uint32_t header_length = (data[0] & 0x0F) * 4U;

    if ((header_length < IPV4_HEADER_SIZE) || (header_length > length))
    {
        return IPv4ParseResult::BAD_HEADER_LENGTH;
    }

    const uint32_t total_length = LoadBE16(data + 2);

    if ((total_length < header_length) || (total_length > length))
    {
        return IPv4ParseResult::BAD_TOTAL_LENGTH;
    }

    if (InternetChecksum(data, header_length) != 0)
    {
        return IPv4ParseResult::BAD_CHECKSUM;
    }

    header.header_length = header_length;
    header.total_length = total_length;
    header.identification = LoadBE16(data + 4);
    header.fragment = LoadBE16(data + 6);
    header.ttl = data[8];
    header.protocol = data[9];
    header.source = IPv4Address::Load(data + 12);
    header.destination = IPv4Address::Load(data + 16);

    return IPv4ParseResult::SUCCESS;
}

void WriteIPv4Header(uint8_t *data, uint8_t protocol, IPv4Address source, IPv4Address destination, size_t payload_length,
                     uint16_t identification, uint8_t ttl)
{
    data[0] = 0x45;
    data[1] = 0;
    StoreBE16(data + 2, static_cast<uint16_t>(IPV4_HEADER_SIZE + payload_length));
    StoreBE16(data + 4, identification);
    StoreBE16(data + 6, DONT_FRAGMENT);
    data[8] = ttl;
    data[9] = protocol;
    StoreBE16(data + 10, 0);
    source.Store(data + 12);
    destination.Store(data + 16);
    StoreBE16(data + 10, InternetChecksum(data, IPV4_HEADER_SIZE));
}

const char *ToString(IPv4ParseResult result)
{
    switch (result)
    {
    case IPv4ParseResult::SUCCESS:
        return "success";
    case IPv4ParseResult::TOO_SHORT:
        return "too short";
    case IPv4ParseResult::BAD_VERSION:
        return "bad version";
    case IPv4ParseResult::BAD_HEADER_LENGTH:
        return "bad header length";
    case IPv4ParseResult::BAD_TOTAL_LENGTH:
        return "bad total length";
    case IPv4ParseResult::BAD_CHECKSUM:
        return "bad checksum";
    }

    return "unknown";
}
