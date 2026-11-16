// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ipv4_address.h"
#include "utility/mac_address.h"

//  ARP for IPv4 over Ethernet (RFC 826).

constexpr size_t ARP_PACKET_SIZE = 28;

constexpr uint16_t ARP_REQUEST = 1;
constexpr uint16_t ARP_REPLY = 2;

struct ArpPacket
{
    uint16_t operation;
    MACAddress sender_hardware;
    IPv4Address sender_address;
    MACAddress target_hardware;
    IPv4Address target_address;
};

//  False unless the packet is Ethernet / IPv4 with the matching address lengths.  Trailing padding is ignored.

bool ParseArpPacket(const uint8_t *data, size_t length, ArpPacket &packet);

//  ARP_PACKET_SIZE bytes at 'data'.

void WriteArpPacket(uint8_t *data, const ArpPacket &packet);

//  One interface's neighbours.  Times are milliseconds on any monotonic clock.

class ArpCache
{
public:
    static constexpr uint32_t ENTRIES = 16;
    static constexpr uint64_t LIFETIME_MS = 300000;
    static constexpr uint64_t RETRY_MS = 1000;
    static constexpr uint32_t MAX_REQUESTS = 3;
    static constexpr uint64_t NO_DEADLINE = ~0ULL;

    typedef enum class State : uint32_t
    {
        FREE = 0,
        RESOLVING,
        RESOLVED,
    } State;

    struct Entry
    {
        State state = State::FREE;
        IPv4Address address;
        MACAddress hardware;
        uint64_t deadline_ms = 0;   //  RESOLVED: when it expires; RESOLVING: when the next request is due
        uint64_t used_ms = 0;
        uint32_t requests = 0;
    };

    void Clear();

    //  The address's hardware address if it is resolved and current.

    bool Lookup(IPv4Address address, uint64_t now_ms, MACAddress &hardware);

    //  RFC 826's merge: an entry for 'address' is refreshed; one is created only if 'create'.  True when this
    //      resolves an address that was resolving, so the caller can send what it held for it.

    bool Update(IPv4Address address, const MACAddress &hardware, uint64_t now_ms, bool create);

    //  Begins resolving 'address' if it isn't already; true when the caller should send the first request now.

    bool Resolve(IPv4Address address, uint64_t now_ms);

    //  request(address) for each request due again; failed(address) for each that ran out of requests, which is
    //      then forgotten.  Expired entries are freed.

    template <typename Request, typename Failed>
    void Poll(uint64_t now_ms, Request &&request, Failed &&failed)
    {
        for (Entry &entry : entries_)
        {
            if ((entry.state == State::RESOLVED) && (now_ms >= entry.deadline_ms))
            {
                entry.state = State::FREE;
            }
            else if ((entry.state == State::RESOLVING) && (now_ms >= entry.deadline_ms))
            {
                if (entry.requests >= MAX_REQUESTS)
                {
                    entry.state = State::FREE;
                    failed(entry.address);
                }
                else
                {
                    entry.requests++;
                    entry.deadline_ms = now_ms + RETRY_MS;
                    request(entry.address);
                }
            }
        }
    }

    uint64_t NextDeadline() const;

    const Entry &At(uint32_t index) const
    {
        return entries_[index];
    }

private:
    Entry entries_[ENTRIES];

    Entry *Find(IPv4Address address);
    Entry &Allocate(uint64_t now_ms);
};
