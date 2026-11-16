// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/dns.h"

#include <string.h>

#include "net/net_bytes.h"

namespace
{
    constexpr uint16_t FLAG_RESPONSE = 0x8000;
    constexpr uint16_t FLAG_OPCODE = 0x7800;
    constexpr uint16_t FLAG_RECURSION_DESIRED = 0x0100;
    constexpr uint16_t RCODE_MASK = 0x000F;
    constexpr uint16_t RCODE_NAME_ERROR = 3;

    constexpr uint16_t TYPE_A = 1;
    constexpr uint16_t TYPE_CNAME = 5;
    constexpr uint16_t CLASS_IN = 1;

    constexpr size_t MAX_LABEL = 63;
    constexpr uint32_t MAX_POINTERS = 16;
    constexpr uint32_t MAX_CHAIN = 8;           //  CNAMEs followed before giving up
    constexpr size_t RECORD_FIXED = 10;         //  type, class, TTL, data length

    char Lower(char c)
    {
        return ((c >= 'A') && (c <= 'Z')) ? static_cast<char>(c - 'A' + 'a') : c;
    }

    bool IsLabelCharacter(char c)
    {
        return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) || (c == '-');
    }

    //  The name at 'offset' in the message, dotted and lower case, into 'name'; 'offset' moves past it where it sits
    //      (a pointer counts two bytes).  A label holding a dot or a NUL can't be told apart once dotted, so it is
    //      refused, as are pointer loops and names too long.

    bool ReadName(const uint8_t *message, size_t length, size_t &offset, char name[DNS_NAME_BUFFER_SIZE])
    {
        size_t at = offset;
        size_t written = 0;
        uint32_t pointers = 0;
        bool jumped = false;

        for (;;)
        {
            if (at >= length)
            {
                return false;
            }

            const uint8_t label = message[at];

            if (label == 0)
            {
                if (!jumped)
                {
                    offset = at + 1;
                }

                name[written] = '\0';
                return true;
            }

            if ((label & 0xC0) == 0xC0)
            {
                if ((at + 1 >= length) || (++pointers > MAX_POINTERS))
                {
                    return false;
                }

                if (!jumped)
                {
                    offset = at + 2;
                    jumped = true;
                }

                at = ((label & 0x3F) << 8) | message[at + 1];
                continue;
            }

            if ((label & 0xC0) != 0)
            {
                return false;
            }

            if ((at + 1 + label > length) || (written + label + ((written > 0) ? 1 : 0) > DNS_MAX_NAME_LENGTH))
            {
                return false;
            }

            if (written > 0)
            {
                name[written++] = '.';
            }

            for (size_t i = 0; i < label; i++)
            {
                const char c = static_cast<char>(message[at + 1 + i]);

                if ((c == '.') || (c == '\0'))
                {
                    return false;
                }

                name[written++] = Lower(c);
            }

            at += 1 + label;
        }
    }

    bool SameName(const char *left, const char *right)
    {
        return strncmp(left, right, DNS_NAME_BUFFER_SIZE) == 0;
    }
} // namespace

bool NormalizeDnsName(const char *name, char normalized[DNS_NAME_BUFFER_SIZE])
{
    size_t written = 0;
    size_t label = 0;
    bool numeric = true;            //  the current label, so far

    if ((name == nullptr) || (name[0] == '\0') || (name[0] == '.'))
    {
        return false;
    }

    for (const char *at = name; *at != '\0'; at++)
    {
        if (*at == '.')
        {
            if (label == 0)
            {
                return false;
            }

            if (at[1] == '\0')
            {
                break;
            }

            label = 0;
            numeric = true;
        }
        else if (!IsLabelCharacter(*at) || (++label > MAX_LABEL))
        {
            return false;
        }
        else
        {
            numeric = numeric && (*at >= '0') && (*at <= '9');
        }

        if (written >= DNS_MAX_NAME_LENGTH)
        {
            return false;
        }

        normalized[written++] = Lower(*at);
    }

    normalized[written] = '\0';

    //  No top-level domain is all digits (RFC 3696), so "10.0.2" is a mistyped address, not a name.

    return !numeric;
}

size_t WriteDnsQuery(uint8_t *data, uint16_t id, const char *name)
{
    StoreBE16(data, id);
    StoreBE16(data + 2, FLAG_RECURSION_DESIRED);
    StoreBE16(data + 4, 1);
    StoreBE16(data + 6, 0);
    StoreBE16(data + 8, 0);
    StoreBE16(data + 10, 0);

    uint8_t *at = data + DNS_HEADER_SIZE;
    const char *label = name;

    for (;;)
    {
        size_t length = 0;

        while ((label[length] != '\0') && (label[length] != '.'))
        {
            length++;
        }

        *at++ = static_cast<uint8_t>(length);
        memcpy(at, label, length);
        at += length;

        if (label[length] == '\0')
        {
            break;
        }

        label += length + 1;
    }

    *at++ = 0;
    StoreBE16(at, TYPE_A);
    StoreBE16(at + 2, CLASS_IN);

    return static_cast<size_t>(at + 4 - data);
}

DnsResponseResult ParseDnsResponse(const uint8_t *data, size_t length, uint16_t id, const char *name, DnsAnswer &answer)
{
    char owner[DNS_NAME_BUFFER_SIZE];
    char current[DNS_NAME_BUFFER_SIZE];

    if (length < DNS_HEADER_SIZE)
    {
        return DnsResponseResult::MALFORMED;
    }

    const uint16_t flags = LoadBE16(data + 2);

    if ((LoadBE16(data) != id) || ((flags & FLAG_RESPONSE) == 0) || ((flags & FLAG_OPCODE) != 0) || (LoadBE16(data + 4) != 1))
    {
        return DnsResponseResult::NOT_OURS;
    }

    size_t offset = DNS_HEADER_SIZE;

    if (!ReadName(data, length, offset, owner) || (offset + 4 > length))
    {
        return DnsResponseResult::MALFORMED;
    }

    if (!SameName(owner, name) || (LoadBE16(data + offset) != TYPE_A) || (LoadBE16(data + offset + 2) != CLASS_IN))
    {
        return DnsResponseResult::NOT_OURS;
    }

    offset += 4;

    const uint16_t rcode = flags & RCODE_MASK;

    if (rcode == RCODE_NAME_ERROR)
    {
        return DnsResponseResult::NO_ADDRESS;
    }

    if (rcode != 0)
    {
        return DnsResponseResult::SERVER_FAILED;
    }

    //  Check every answer record once, then follow the chain over them.

    const uint16_t answers = LoadBE16(data + 6);
    const size_t first_answer = offset;

    for (uint16_t i = 0; i < answers; i++)
    {
        if (!ReadName(data, length, offset, owner) || (offset + RECORD_FIXED > length) ||
            (offset + RECORD_FIXED + LoadBE16(data + offset + 8) > length))
        {
            return DnsResponseResult::MALFORMED;
        }

        offset += RECORD_FIXED + LoadBE16(data + offset + 8);
    }

    strlcpy(current, name, sizeof(current));
    uint32_t ttl = 0xFFFFFFFFU;

    for (uint32_t link = 0; link <= MAX_CHAIN; link++)
    {
        bool moved = false;

        offset = first_answer;

        for (uint16_t i = 0; (i < answers) && !moved; i++)
        {
            ReadName(data, length, offset, owner);

            const uint16_t type = LoadBE16(data + offset);
            const uint16_t record_class = LoadBE16(data + offset + 2);
            const uint32_t record_ttl = LoadBE32(data + offset + 4);
            const uint16_t data_length = LoadBE16(data + offset + 8);
            size_t record_data = offset + RECORD_FIXED;

            offset = record_data + data_length;

            if ((record_class != CLASS_IN) || !SameName(owner, current))
            {
                continue;
            }

            ttl = (record_ttl < ttl) ? record_ttl : ttl;

            if ((type == TYPE_A) && (data_length == 4))
            {
                answer.address = IPv4Address::Load(data + record_data);
                answer.ttl_seconds = ttl;
                return DnsResponseResult::ADDRESS;
            }

            if (type == TYPE_CNAME)
            {
                if (!ReadName(data, record_data + data_length, record_data, current))
                {
                    return DnsResponseResult::MALFORMED;
                }

                moved = true;
            }
        }

        if (!moved)
        {
            break;
        }
    }

    return DnsResponseResult::NO_ADDRESS;
}

bool DnsCache::Lookup(const char *name, uint64_t now_ms, IPv4Address &address) const
{
    for (const Entry &entry : entries_)
    {
        if (entry.used && (now_ms < entry.expires_ms) && SameName(entry.name, name))
        {
            address = entry.address;
            return true;
        }
    }

    return false;
}

void DnsCache::Insert(const char *name, IPv4Address address, uint32_t ttl_seconds, uint64_t now_ms)
{
    if (ttl_seconds == 0)
    {
        return;
    }

    Entry *slot = nullptr;

    for (Entry &entry : entries_)
    {
        if (entry.used && SameName(entry.name, name))
        {
            slot = &entry;
            break;
        }

        if ((slot == nullptr) || (slot->used && (!entry.used || (entry.expires_ms < slot->expires_ms))))
        {
            slot = &entry;
        }
    }

    const uint32_t ttl = (ttl_seconds < MAX_TTL_SECONDS) ? ttl_seconds : MAX_TTL_SECONDS;

    slot->used = true;
    strlcpy(slot->name, name, sizeof(slot->name));
    slot->address = address;
    slot->expires_ms = now_ms + static_cast<uint64_t>(ttl) * 1000;
}

void DnsCache::Clear()
{
    for (Entry &entry : entries_)
    {
        entry.used = false;
    }
}
