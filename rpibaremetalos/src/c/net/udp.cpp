// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/udp.h"

#include "net/ipv4.h"
#include "net/net_bytes.h"

namespace
{
    //  The sum of the pseudo-header: addresses, protocol and UDP length.

    uint32_t PseudoHeaderSum(IPv4Address source, IPv4Address destination, size_t udp_length)
    {
        uint8_t pseudo[12];

        source.Store(pseudo);
        destination.Store(pseudo + 4);
        pseudo[8] = 0;
        pseudo[9] = IP_PROTOCOL_UDP;
        StoreBE16(pseudo + 10, static_cast<uint16_t>(udp_length));

        return ChecksumAdd(0, pseudo, sizeof(pseudo));
    }
} // namespace

bool ParseUdpDatagram(const uint8_t *data, size_t length, IPv4Address source, IPv4Address destination, UdpDatagram &datagram)
{
    if (length < UDP_HEADER_SIZE)
    {
        return false;
    }

    const size_t udp_length = LoadBE16(data + 4);

    if ((udp_length < UDP_HEADER_SIZE) || (udp_length > length))
    {
        return false;
    }

    //  A zero checksum means the sender computed none.

    if ((LoadBE16(data + 6) != 0) && (ChecksumFinish(ChecksumAdd(PseudoHeaderSum(source, destination, udp_length), data, udp_length)) != 0))
    {
        return false;
    }

    datagram.source_port = LoadBE16(data);
    datagram.destination_port = LoadBE16(data + 2);
    datagram.payload = data + UDP_HEADER_SIZE;
    datagram.payload_length = udp_length - UDP_HEADER_SIZE;

    return true;
}

size_t WriteUdpHeader(uint8_t *data, IPv4Address source, IPv4Address destination, uint16_t source_port, uint16_t destination_port,
                      size_t payload_length)
{
    const size_t udp_length = UDP_HEADER_SIZE + payload_length;

    StoreBE16(data, source_port);
    StoreBE16(data + 2, destination_port);
    StoreBE16(data + 4, static_cast<uint16_t>(udp_length));
    StoreBE16(data + 6, 0);

    uint16_t checksum = ChecksumFinish(ChecksumAdd(PseudoHeaderSum(source, destination, udp_length), data, udp_length));

    //  A computed 0 goes out as all ones: 0 would say there is no checksum.

    StoreBE16(data + 6, (checksum == 0) ? 0xFFFF : checksum);

    return udp_length;
}
