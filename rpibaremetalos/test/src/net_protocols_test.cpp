// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "net/arp.h"
#include "net/ethernet.h"
#include "net/icmp.h"
#include "net/ipv4.h"
#include "net/ipv4_address.h"
#include "net/net_bytes.h"

#include <string.h>

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(IPv4AddressTests)
    {};

    TEST_GROUP(InternetChecksumTests)
    {};

    TEST_GROUP(ArpPacketTests)
    {};

    TEST_GROUP(ArpCacheTests)
    {};

    TEST_GROUP(IPv4HeaderTests)
    {};

    TEST_GROUP(IcmpTests)
    {};
#pragma GCC diagnostic pop

    const IPv4Address HOST(10, 0, 2, 15);
    const IPv4Address PEER(10, 0, 2, 2);
    const MACAddress HOST_MAC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x01);
    const MACAddress PEER_MAC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x02);

    TEST(IPv4AddressTests, ParsesDottedDecimal)
    {
        IPv4Address address;

        CHECK_TRUE(IPv4Address::FromString("10.0.2.15", address));
        CHECK_EQUAL(0x0A00020FU, address.Value());
        CHECK_TRUE(IPv4Address::FromString("255.255.255.255", address));
        CHECK_TRUE(address.IsBroadcast());
        CHECK_TRUE(IPv4Address::FromString("0.0.0.0", address));
        CHECK_TRUE(address.IsUnspecified());
        CHECK_TRUE(IPv4Address::FromString("001.002.003.004", address));
        CHECK_EQUAL(0x01020304U, address.Value());
    }

    TEST(IPv4AddressTests, RejectsMalformedText)
    {
        IPv4Address address(1, 2, 3, 4);

        CHECK_FALSE(IPv4Address::FromString(nullptr, address));
        CHECK_FALSE(IPv4Address::FromString("", address));
        CHECK_FALSE(IPv4Address::FromString("10.0.2", address));
        CHECK_FALSE(IPv4Address::FromString("10.0.2.15.1", address));
        CHECK_FALSE(IPv4Address::FromString("10.0.2.256", address));
        CHECK_FALSE(IPv4Address::FromString("10.0.2.1000", address));
        CHECK_FALSE(IPv4Address::FromString("10..2.15", address));
        CHECK_FALSE(IPv4Address::FromString("10.0.2.15 ", address));
        CHECK_FALSE(IPv4Address::FromString("-1.0.2.15", address));
        CHECK_FALSE(IPv4Address::FromString("a.b.c.d", address));
        CHECK_EQUAL(0x01020304U, address.Value());
    }

    TEST(IPv4AddressTests, ParsesPrefixNotation)
    {
        IPv4Address address;
        uint32_t length = 99;

        CHECK_TRUE(IPv4Address::FromPrefixString("10.0.2.15/24", address, length));
        CHECK_EQUAL(HOST.Value(), address.Value());
        CHECK_EQUAL(24U, length);
        CHECK_TRUE(IPv4Address::FromPrefixString("0.0.0.0/0", address, length));
        CHECK_EQUAL(0U, length);
        CHECK_FALSE(IPv4Address::FromPrefixString("10.0.2.15", address, length));
        CHECK_FALSE(IPv4Address::FromPrefixString("10.0.2.15/", address, length));
        CHECK_FALSE(IPv4Address::FromPrefixString("10.0.2.15/33", address, length));
        CHECK_FALSE(IPv4Address::FromPrefixString("10.0.2.15/24x", address, length));
    }

    TEST(IPv4AddressTests, FormatsAsDottedDecimal)
    {
        IPv4Address::ToStringBuffer buffer;

        STRCMP_EQUAL("10.0.2.15", HOST.ToString(buffer));
        STRCMP_EQUAL("0.0.0.0", IPv4Address().ToString(buffer));
        STRCMP_EQUAL("255.255.255.255", IPv4Address::Broadcast().ToString(buffer));
        STRCMP_EQUAL("192.168.100.9", IPv4Address(192, 168, 100, 9).ToString(buffer));
    }

    TEST(IPv4AddressTests, SubnetArithmetic)
    {
        CHECK_EQUAL(0xFFFFFF00U, IPv4Address::Netmask(24).Value());
        CHECK_EQUAL(0U, IPv4Address::Netmask(0).Value());
        CHECK_EQUAL(0xFFFFFFFFU, IPv4Address::Netmask(32).Value());
        CHECK_EQUAL(0xFFFFFFFCU, IPv4Address::Netmask(30).Value());

        CHECK_TRUE(PEER.InSubnet(HOST, 24));
        CHECK_FALSE(IPv4Address(10, 0, 3, 2).InSubnet(HOST, 24));
        CHECK_TRUE(IPv4Address(10, 0, 3, 2).InSubnet(HOST, 16));
        CHECK_EQUAL(IPv4Address(10, 0, 2, 255).Value(), HOST.SubnetBroadcast(24).Value());
        CHECK_TRUE(IPv4Address(224, 0, 0, 1).IsMulticast());
        CHECK_FALSE(IPv4Address(223, 255, 255, 255).IsMulticast());
    }

    TEST(InternetChecksumTests, MatchesRfc1071Example)
    {
        const uint8_t data[] = {0x00, 0x01, 0xF2, 0x03, 0xF4, 0xF5, 0xF6, 0xF7};

        CHECK_EQUAL(0x220D, InternetChecksum(data, sizeof(data)));
    }

    TEST(InternetChecksumTests, OddLengthPadsWithZero)
    {
        const uint8_t odd[] = {0x12, 0x34, 0x56};
        const uint8_t even[] = {0x12, 0x34, 0x56, 0x00};

        CHECK_EQUAL(InternetChecksum(even, sizeof(even)), InternetChecksum(odd, sizeof(odd)));
    }

    TEST(InternetChecksumTests, DataWithItsChecksumSumsToZero)
    {
        uint8_t data[] = {0x45, 0x00, 0x00, 0x54, 0x12, 0x34, 0x40, 0x00, 0x40, 0x01, 0x00, 0x00, 10, 0, 2, 15, 10, 0, 2, 2};

        StoreBE16(data + 10, InternetChecksum(data, sizeof(data)));

        CHECK_EQUAL(0, InternetChecksum(data, sizeof(data)));
        CHECK_EQUAL(0, ChecksumFinish(ChecksumAdd(ChecksumAdd(0, data, 8), data + 8, sizeof(data) - 8)));
    }

    TEST(ArpPacketTests, RoundTrips)
    {
        uint8_t data[ARP_PACKET_SIZE + 4] = {};
        const ArpPacket sent = {ARP_REQUEST, HOST_MAC, HOST, MACAddress(), PEER};
        ArpPacket received;

        WriteArpPacket(data, sent);

        CHECK_TRUE(ParseArpPacket(data, sizeof(data), received));
        CHECK_EQUAL(ARP_REQUEST, received.operation);
        CHECK_TRUE(received.sender_hardware == HOST_MAC);
        CHECK_EQUAL(HOST.Value(), received.sender_address.Value());
        CHECK_TRUE(received.target_hardware == MACAddress());
        CHECK_EQUAL(PEER.Value(), received.target_address.Value());
    }

    TEST(ArpPacketTests, RejectsOtherHardwareProtocolsAndShortPackets)
    {
        uint8_t data[ARP_PACKET_SIZE];
        ArpPacket packet;
        const ArpPacket sent = {ARP_REPLY, HOST_MAC, HOST, PEER_MAC, PEER};

        WriteArpPacket(data, sent);
        CHECK_FALSE(ParseArpPacket(data, ARP_PACKET_SIZE - 1, packet));

        const size_t fields[] = {1, 3, 4, 5}; //  hardware type, protocol type, and the two lengths

        for (size_t field : fields)
        {
            WriteArpPacket(data, sent);
            data[field] ^= 0x01;
            CHECK_FALSE(ParseArpPacket(data, sizeof(data), packet));
        }
    }

    TEST(ArpCacheTests, ResolvesAndLooksUp)
    {
        ArpCache cache;
        MACAddress hardware;

        CHECK_FALSE(cache.Lookup(PEER, 0, hardware));
        CHECK_TRUE(cache.Resolve(PEER, 0));
        CHECK_FALSE(cache.Resolve(PEER, 10));
        CHECK_FALSE(cache.Lookup(PEER, 10, hardware));
        CHECK_TRUE(cache.Update(PEER, PEER_MAC, 20, false));
        CHECK_TRUE(cache.Lookup(PEER, 30, hardware));
        CHECK_TRUE(hardware == PEER_MAC);
        CHECK_FALSE(cache.Update(PEER, PEER_MAC, 40, false));
    }

    TEST(ArpCacheTests, CreatesOnlyWhenAsked)
    {
        ArpCache cache;
        MACAddress hardware;

        CHECK_FALSE(cache.Update(PEER, PEER_MAC, 0, false));
        CHECK_FALSE(cache.Lookup(PEER, 0, hardware));
        CHECK_FALSE(cache.Update(PEER, PEER_MAC, 0, true));
        CHECK_TRUE(cache.Lookup(PEER, 0, hardware));
    }

    TEST(ArpCacheTests, EntriesExpire)
    {
        ArpCache cache;
        MACAddress hardware;

        cache.Update(PEER, PEER_MAC, 1000, true);

        CHECK_EQUAL(1000 + ArpCache::LIFETIME_MS, cache.NextDeadline());
        CHECK_TRUE(cache.Lookup(PEER, 1000 + ArpCache::LIFETIME_MS - 1, hardware));
        CHECK_FALSE(cache.Lookup(PEER, 1000 + ArpCache::LIFETIME_MS, hardware));
        CHECK_TRUE(cache.Resolve(PEER, 1000 + ArpCache::LIFETIME_MS));
    }

    TEST(ArpCacheTests, RetriesThenFails)
    {
        ArpCache cache;
        uint32_t requests = 0;
        uint32_t failures = 0;
        uint64_t now = 0;

        cache.Resolve(PEER, now);

        for (; now <= 10 * ArpCache::RETRY_MS; now += ArpCache::RETRY_MS / 4)
        {
            cache.Poll(now, [&](IPv4Address address)
                       { requests++; CHECK_EQUAL(PEER.Value(), address.Value()); },
                       [&](IPv4Address address)
                       { failures++; CHECK_EQUAL(PEER.Value(), address.Value()); });
        }

        CHECK_EQUAL(ArpCache::MAX_REQUESTS - 1, requests);
        CHECK_EQUAL(1U, failures);
        CHECK_EQUAL(ArpCache::NO_DEADLINE, cache.NextDeadline());
    }

    TEST(ArpCacheTests, EvictsTheLeastRecentlyUsedWhenFull)
    {
        ArpCache cache;
        MACAddress hardware;

        for (uint32_t i = 0; i < ArpCache::ENTRIES; i++)
        {
            cache.Update(IPv4Address(10, 0, 2, static_cast<uint8_t>(100 + i)), PEER_MAC, i, true);
        }

        CHECK_TRUE(cache.Lookup(IPv4Address(10, 0, 2, 100), 50, hardware)); //  now the most recently used

        cache.Update(IPv4Address(10, 0, 2, 200), PEER_MAC, 60, true);

        CHECK_TRUE(cache.Lookup(IPv4Address(10, 0, 2, 100), 70, hardware));
        CHECK_FALSE(cache.Lookup(IPv4Address(10, 0, 2, 101), 70, hardware));
        CHECK_TRUE(cache.Lookup(IPv4Address(10, 0, 2, 200), 70, hardware));
    }

    TEST(IPv4HeaderTests, RoundTrips)
    {
        uint8_t data[IPV4_HEADER_SIZE + 8 + 6] = {};
        IPv4Header header;

        WriteIPv4Header(data, IP_PROTOCOL_ICMP, HOST, PEER, 8, 0x1234, IPV4_DEFAULT_TTL);

        CHECK_EQUAL(0, InternetChecksum(data, IPV4_HEADER_SIZE));
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::SUCCESS), static_cast<int>(ParseIPv4Header(data, sizeof(data), header)));
        CHECK_EQUAL(IPV4_HEADER_SIZE, header.header_length);
        CHECK_EQUAL(IPV4_HEADER_SIZE + 8, header.total_length);
        CHECK_EQUAL(0x1234, header.identification);
        CHECK_EQUAL(IP_PROTOCOL_ICMP, header.protocol);
        CHECK_EQUAL(IPV4_DEFAULT_TTL, header.ttl);
        CHECK_EQUAL(HOST.Value(), header.source.Value());
        CHECK_EQUAL(PEER.Value(), header.destination.Value());
        CHECK_FALSE(header.IsFragment());
    }

    TEST(IPv4HeaderTests, RejectsEachMalformation)
    {
        uint8_t data[64];
        IPv4Header header;

        auto parse = [&](size_t length)
        { return static_cast<int>(ParseIPv4Header(data, length, header)); };

        auto fresh = [&]()
        { memset(data, 0, sizeof(data)); WriteIPv4Header(data, IP_PROTOCOL_UDP, HOST, PEER, 20, 1, 64); };

        fresh();
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::TOO_SHORT), parse(19));

        fresh();
        data[0] = 0x65;
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::BAD_VERSION), parse(40));

        fresh();
        data[0] = 0x44;
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::BAD_HEADER_LENGTH), parse(40));

        fresh();
        data[0] = 0x4F; //  60 bytes of header in 40
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::BAD_HEADER_LENGTH), parse(40));

        fresh();
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::BAD_TOTAL_LENGTH), parse(39));

        fresh();
        StoreBE16(data + 2, 19);
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::BAD_TOTAL_LENGTH), parse(40));

        fresh();
        data[15] ^= 0x01;
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::BAD_CHECKSUM), parse(40));
    }

    TEST(IPv4HeaderTests, AcceptsOptionsAndPadding)
    {
        uint8_t data[IPV4_HEADER_SIZE + 4 + 8 + 10] = {};
        IPv4Header header;

        data[0] = 0x46; //  one word of options
        StoreBE16(data + 2, IPV4_HEADER_SIZE + 4 + 8);
        data[8] = 64;
        data[9] = IP_PROTOCOL_ICMP;
        HOST.Store(data + 12);
        PEER.Store(data + 16);
        data[20] = 0x01; //  no-op options
        data[21] = 0x01;
        data[22] = 0x01;
        data[23] = 0x01;
        StoreBE16(data + 10, InternetChecksum(data, IPV4_HEADER_SIZE + 4));

        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::SUCCESS), static_cast<int>(ParseIPv4Header(data, sizeof(data), header)));
        CHECK_EQUAL(24U, header.header_length);
        CHECK_EQUAL(32U, header.total_length);
    }

    TEST(IPv4HeaderTests, FragmentsAreRecognised)
    {
        IPv4Header header = {};

        header.fragment = 0x2000; //  more fragments
        CHECK_TRUE(header.IsFragment());
        header.fragment = 0x0010; //  an offset
        CHECK_TRUE(header.IsFragment());
        header.fragment = 0x4000; //  don't fragment alone
        CHECK_FALSE(header.IsFragment());
    }

    TEST(IcmpTests, EchoRoundTrips)
    {
        uint8_t data[ICMP_HEADER_SIZE + 16];
        uint8_t payload[16];
        IcmpMessage message;

        for (uint32_t i = 0; i < sizeof(payload); i++)
        {
            payload[i] = static_cast<uint8_t>(0xA0 + i);
        }

        CHECK_EQUAL(sizeof(data), WriteIcmpEcho(data, ICMP_ECHO_REQUEST, 0x5E01, 7, payload, sizeof(payload)));
        CHECK_TRUE(ParseIcmpMessage(data, sizeof(data), message));
        CHECK_EQUAL(ICMP_ECHO_REQUEST, message.type);
        CHECK_EQUAL(0x5E01, message.identifier);
        CHECK_EQUAL(7, message.sequence);
        CHECK_EQUAL(sizeof(payload), message.data_length);
        CHECK_EQUAL(0, memcmp(payload, message.data, sizeof(payload)));
    }

    TEST(IcmpTests, PayloadMayAlreadyBeInPlace)
    {
        uint8_t data[ICMP_HEADER_SIZE + 4] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4};
        IcmpMessage message;

        WriteIcmpEcho(data, ICMP_ECHO_REPLY, 1, 2, data + ICMP_HEADER_SIZE, 4);

        CHECK_TRUE(ParseIcmpMessage(data, sizeof(data), message));
        CHECK_EQUAL(3, message.data[2]);
    }

    TEST(IcmpTests, RejectsShortOrCorruptMessages)
    {
        uint8_t data[ICMP_HEADER_SIZE + 4] = {};
        IcmpMessage message;

        WriteIcmpEcho(data, ICMP_ECHO_REQUEST, 1, 2, data + ICMP_HEADER_SIZE, 4);

        CHECK_FALSE(ParseIcmpMessage(data, ICMP_HEADER_SIZE - 1, message));
        data[9] ^= 0x40;
        CHECK_FALSE(ParseIcmpMessage(data, sizeof(data), message));
    }

    TEST(IcmpTests, QuoteNamesTheEchoThatFailed)
    {
        uint8_t data[IPV4_HEADER_SIZE + ICMP_HEADER_SIZE];
        IcmpQuote quote;

        WriteIPv4Header(data, IP_PROTOCOL_ICMP, HOST, IPv4Address(192, 0, 2, 1), 64, 9, 64);
        WriteIcmpEcho(data + IPV4_HEADER_SIZE, ICMP_ECHO_REQUEST, 0x5E03, 42, nullptr, 0);

        CHECK_TRUE(ParseIcmpQuote(data, sizeof(data), quote));
        CHECK_TRUE(quote.echo_request);
        CHECK_EQUAL(HOST.Value(), quote.source.Value());
        CHECK_EQUAL(IPv4Address(192, 0, 2, 1).Value(), quote.destination.Value());
        CHECK_EQUAL(0x5E03, quote.identifier);
        CHECK_EQUAL(42, quote.sequence);

        CHECK_FALSE(ParseIcmpQuote(data, sizeof(data) - 1, quote));

        data[9] = IP_PROTOCOL_UDP;
        CHECK_TRUE(ParseIcmpQuote(data, sizeof(data), quote));
        CHECK_FALSE(quote.echo_request);
    }
} // namespace
