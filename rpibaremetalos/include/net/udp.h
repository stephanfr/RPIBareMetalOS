// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ipv4_address.h"

//  UDP (RFC 768) over IPv4.

constexpr size_t UDP_HEADER_SIZE = 8;

struct UdpDatagram
{
    uint16_t source_port;
    uint16_t destination_port;
    const uint8_t *payload;
    size_t payload_length;
};

//  The datagram in an IPv4 payload from 'source' to 'destination'.  False if it is shorter than its header, its length
//      field runs past 'length', or its checksum is present and wrong.  Bytes past the length field are ignored.

bool ParseUdpDatagram(const uint8_t *data, size_t length, IPv4Address source, IPv4Address destination, UdpDatagram &datagram);

//  The header and checksum for the 'payload_length' bytes already at data + UDP_HEADER_SIZE; the datagram's length.

size_t WriteUdpHeader(uint8_t *data, IPv4Address source, IPv4Address destination, uint16_t source_port, uint16_t destination_port,
                      size_t payload_length);
