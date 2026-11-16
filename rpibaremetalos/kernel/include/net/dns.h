// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ipv4_address.h"

//  DNS (RFC 1035) for a stub resolver: A queries over UDP, their responses, and a cache.

constexpr uint16_t DNS_SERVER_PORT = 53;
constexpr size_t DNS_HEADER_SIZE = 12;
constexpr size_t DNS_MAX_NAME_LENGTH = 253;     //  dotted, without a trailing dot
constexpr size_t DNS_NAME_BUFFER_SIZE = DNS_MAX_NAME_LENGTH + 1;
constexpr size_t DNS_MAX_QUERY = DNS_HEADER_SIZE + DNS_MAX_NAME_LENGTH + 2 + 4;

//  Labels of 1-63 letters, digits and hyphens, joined by dots, at most DNS_MAX_NAME_LENGTH, with an optional trailing
//      dot and a last label that isn't all digits.  Into 'normalized': lower case, without the trailing dot.

bool NormalizeDnsName(const char *name, char normalized[DNS_NAME_BUFFER_SIZE]);

//  An A query for a normalized name, recursion desired; its length.

size_t WriteDnsQuery(uint8_t *data, uint16_t id, const char *name);

typedef enum class DnsResponseResult : uint32_t
{
    ADDRESS = 0,
    NO_ADDRESS,         //  the name doesn't exist, or has no A record
    SERVER_FAILED,      //  any other error the server reported
    NOT_OURS,           //  not a response to our query: id, question or flags differ
    MALFORMED,
} DnsResponseResult;

struct DnsAnswer
{
    IPv4Address address;
    uint32_t ttl_seconds;       //  the smallest along the CNAME chain to the address
};

//  The response to query 'id' for normalized 'name'.  Follows CNAMEs within the answer section; names may be
//      compressed, and a pointer loop or a name too long is MALFORMED.

DnsResponseResult ParseDnsResponse(const uint8_t *data, size_t length, uint16_t id, const char *name, DnsAnswer &answer);

//  Names to addresses until their TTLs run out.  Times are milliseconds on any monotonic clock; names normalized.

class DnsCache
{
public:
    static constexpr uint32_t ENTRIES = 16;
    static constexpr uint32_t MAX_TTL_SECONDS = 86400;

    bool Lookup(const char *name, uint64_t now_ms, IPv4Address &address) const;

    //  A TTL of 0 isn't cached.  When full, the entry that expires first makes way.

    void Insert(const char *name, IPv4Address address, uint32_t ttl_seconds, uint64_t now_ms);

    void Clear();

private:
    struct Entry
    {
        bool used = false;
        char name[DNS_NAME_BUFFER_SIZE];
        IPv4Address address;
        uint64_t expires_ms = 0;
    };

    Entry entries_[ENTRIES];
};
