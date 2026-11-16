// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/arp.h"

#include "net/ethernet.h"
#include "net/net_bytes.h"

namespace
{
    constexpr uint16_t HARDWARE_ETHERNET = 1;
    constexpr uint8_t IPV4_ADDRESS_LENGTH = 4;
} // namespace

bool ParseArpPacket(const uint8_t *data, size_t length, ArpPacket &packet)
{
    if ((length < ARP_PACKET_SIZE) || (LoadBE16(data) != HARDWARE_ETHERNET) || (LoadBE16(data + 2) != ETHERTYPE_IPV4) ||
        (data[4] != MACAddress::MAC_ADDRESS_LENGTH) || (data[5] != IPV4_ADDRESS_LENGTH))
    {
        return false;
    }

    packet.operation = LoadBE16(data + 6);
    packet.sender_hardware = MACAddress(data + 8);
    packet.sender_address = IPv4Address::Load(data + 14);
    packet.target_hardware = MACAddress(data + 18);
    packet.target_address = IPv4Address::Load(data + 24);

    return true;
}

void WriteArpPacket(uint8_t *data, const ArpPacket &packet)
{
    StoreBE16(data, HARDWARE_ETHERNET);
    StoreBE16(data + 2, ETHERTYPE_IPV4);
    data[4] = MACAddress::MAC_ADDRESS_LENGTH;
    data[5] = IPV4_ADDRESS_LENGTH;
    StoreBE16(data + 6, packet.operation);
    memcpy(data + 8, packet.sender_hardware.Bytes(), MACAddress::MAC_ADDRESS_LENGTH);
    packet.sender_address.Store(data + 14);
    memcpy(data + 18, packet.target_hardware.Bytes(), MACAddress::MAC_ADDRESS_LENGTH);
    packet.target_address.Store(data + 24);
}

void ArpCache::Clear()
{
    for (Entry &entry : entries_)
    {
        entry = Entry();
    }
}

ArpCache::Entry *ArpCache::Find(IPv4Address address)
{
    for (Entry &entry : entries_)
    {
        if ((entry.state != State::FREE) && (entry.address == address))
        {
            return &entry;
        }
    }

    return nullptr;
}

//  A free entry; else the least recently used resolved one; else the resolving one asked about longest ago.

ArpCache::Entry &ArpCache::Allocate(uint64_t now_ms)
{
    Entry *victim = nullptr;

    for (Entry &entry : entries_)
    {
        if ((entry.state == State::FREE) || ((entry.state == State::RESOLVED) && (now_ms >= entry.deadline_ms)))
        {
            return entry;
        }

        if ((entry.state == State::RESOLVED) &&
            ((victim == nullptr) || (victim->state != State::RESOLVED) || (entry.used_ms < victim->used_ms)))
        {
            victim = &entry;
        }
        else if ((entry.state == State::RESOLVING) && ((victim == nullptr) || ((victim->state == State::RESOLVING) && (entry.used_ms < victim->used_ms))))
        {
            victim = &entry;
        }
    }

    return *victim;
}

bool ArpCache::Lookup(IPv4Address address, uint64_t now_ms, MACAddress &hardware)
{
    Entry *entry = Find(address);

    if ((entry == nullptr) || (entry->state != State::RESOLVED) || (now_ms >= entry->deadline_ms))
    {
        return false;
    }

    entry->used_ms = now_ms;
    hardware = entry->hardware;

    return true;
}

bool ArpCache::Update(IPv4Address address, const MACAddress &hardware, uint64_t now_ms, bool create)
{
    Entry *entry = Find(address);

    if (entry == nullptr)
    {
        if (!create)
        {
            return false;
        }

        entry = &Allocate(now_ms);
        entry->used_ms = now_ms;
    }

    const bool was_resolving = (entry->state == State::RESOLVING);

    entry->state = State::RESOLVED;
    entry->address = address;
    entry->hardware = hardware;
    entry->deadline_ms = now_ms + LIFETIME_MS;
    entry->requests = 0;

    return was_resolving;
}

bool ArpCache::Resolve(IPv4Address address, uint64_t now_ms)
{
    Entry *entry = Find(address);

    if ((entry != nullptr) && ((entry->state == State::RESOLVING) || (now_ms < entry->deadline_ms)))
    {
        return false;
    }

    if (entry == nullptr)
    {
        entry = &Allocate(now_ms);
    }

    entry->state = State::RESOLVING;
    entry->address = address;
    entry->hardware = MACAddress();
    entry->deadline_ms = now_ms + RETRY_MS;
    entry->used_ms = now_ms;
    entry->requests = 1;

    return true;
}

uint64_t ArpCache::NextDeadline() const
{
    uint64_t next = NO_DEADLINE;

    for (const Entry &entry : entries_)
    {
        if ((entry.state != State::FREE) && (entry.deadline_ms < next))
        {
            next = entry.deadline_ms;
        }
    }

    return next;
}
