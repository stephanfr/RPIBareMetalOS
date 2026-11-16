// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "net/net_bytes.h"
#include "utility/mac_address.h"

constexpr size_t ETHERNET_HEADER_SIZE = 14;
constexpr size_t ETHERNET_MIN_FRAME = 60;           //  without the FCS; shorter frames are padded with zeros
constexpr size_t ETHERNET_MAX_PAYLOAD = 1500;
constexpr size_t ETHERNET_MAX_FRAME = ETHERNET_HEADER_SIZE + ETHERNET_MAX_PAYLOAD;

constexpr uint16_t ETHERTYPE_IPV4 = 0x0800;
constexpr uint16_t ETHERTYPE_ARP = 0x0806;

const MACAddress ETHERNET_BROADCAST(0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF);

struct EthernetHeader
{
    MACAddress destination;
    MACAddress source;
    uint16_t ethertype;
};

inline bool ParseEthernetHeader(const uint8_t *frame, size_t length, EthernetHeader &header)
{
    if (length < ETHERNET_HEADER_SIZE)
    {
        return false;
    }

    header.destination = MACAddress(frame);
    header.source = MACAddress(frame + MACAddress::MAC_ADDRESS_LENGTH);
    header.ethertype = LoadBE16(frame + 2 * MACAddress::MAC_ADDRESS_LENGTH);

    return true;
}

inline void WriteEthernetHeader(uint8_t *frame, const MACAddress &destination, const MACAddress &source, uint16_t ethertype)
{
    memcpy(frame, destination.Bytes(), MACAddress::MAC_ADDRESS_LENGTH);
    memcpy(frame + MACAddress::MAC_ADDRESS_LENGTH, source.Bytes(), MACAddress::MAC_ADDRESS_LENGTH);
    StoreBE16(frame + 2 * MACAddress::MAC_ADDRESS_LENGTH, ethertype);
}

//  Group (multicast or broadcast) addresses have the low bit of their first byte set.

inline bool IsGroupAddress(const MACAddress &address)
{
    return (address[0] & 0x01) != 0;
}
