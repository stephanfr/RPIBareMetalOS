// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "net/arp.h"
#include "net/dhcp.h"
#include "net/dns.h"
#include "net/ethernet.h"
#include "net/ipv4.h"
#include "net/network_stack.h"
#include "net/udp.h"

#include <string.h>

namespace
{
    using Counter = NetworkStack::Counter;
    using LookupState = NetworkStack::LookupState;
    using State = DhcpClient::State;
    using Event = DhcpClient::Event;

    const MACAddress HOST_MAC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x01);
    const MACAddress SERVER_MAC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x02);
    const IPv4Address HOST(10, 0, 2, 15);
    const IPv4Address SERVER(10, 0, 2, 2);
    const IPv4Address OTHER(10, 0, 2, 7);
    const IPv4Address MASK_24(255, 255, 255, 0);

    uint64_t random_state = 0x0123456789ABCDEFULL;

    uint32_t NextRandom()
    {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 7;
        random_state ^= random_state << 17;

        return static_cast<uint32_t>(random_state);
    }

    //  The value of option 'code' in a DHCP message, or null.

    const uint8_t *FindOption(const uint8_t *message, size_t length, uint8_t code, uint8_t &option_length)
    {
        for (size_t at = DHCP_MIN_MESSAGE; at + 1 < length;)
        {
            if (message[at] == 0)
            {
                at++;
                continue;
            }

            if (message[at] == 255)
            {
                break;
            }

            if (message[at] == code)
            {
                option_length = message[at + 1];
                return message + at + 2;
            }

            at += 2 + message[at + 1];
        }

        return nullptr;
    }

    //  A server's reply to the client at HOST_MAC.

    DhcpMessage Reply(DhcpMessageType type, uint32_t xid, IPv4Address your_address = HOST, uint32_t lease_seconds = 3600)
    {
        DhcpMessage reply;

        reply.op = DHCP_BOOTREPLY;
        reply.xid = xid;
        reply.your_address = your_address;
        reply.client_hardware = HOST_MAC;
        reply.type = type;
        reply.server_identifier = SERVER;

        if (type != DhcpMessageType::NAK)
        {
            reply.subnet_mask = MASK_24;
            reply.router = SERVER;
            reply.dns_server = SERVER;
            reply.lease_seconds = lease_seconds;
        }
        else
        {
            reply.your_address = IPv4Address();
        }

        return reply;
    }

    //  Records what a DhcpClient sends.

    class RecordingSender : public DhcpSender
    {
    public:
        static constexpr uint32_t CAPACITY = 16;

        void SendDhcp(const uint8_t *message, size_t length, IPv4Address source, IPv4Address destination) override
        {
            if (count < CAPACITY)
            {
                CHECK(ParseDhcpMessage(message, length, messages[count]));
                sources[count] = source;
                destinations[count] = destination;
            }

            count++;
        }

        const DhcpMessage &Last() const
        {
            return messages[count - 1];
        }

        uint32_t count = 0;
        DhcpMessage messages[CAPACITY];
        IPv4Address sources[CAPACITY];
        IPv4Address destinations[CAPACITY];
    };

    //  Records what the stack transmits, as network_stack_test.cpp's does.

    class FakeInterface : public NetworkInterface
    {
    public:
        static constexpr uint32_t CAPACITY = 32;

        const char *Name() const override
        {
            return "fake0";
        }

        MACAddress Address() const override
        {
            return HOST_MAC;
        }

        uint32_t MTU() const override
        {
            return 1500;
        }

        bool LinkUp() const override
        {
            return true;
        }

        TransmitResult Transmit(const uint8_t *frame, size_t length) override
        {
            if (count >= CAPACITY)
            {
                return TransmitResult::FULL;
            }

            memcpy(frames[count], frame, length);
            lengths[count++] = length;

            return TransmitResult::SENT;
        }

        bool Receive(uint8_t *, size_t, size_t &) override
        {
            return false;
        }

        bool WaitForActivity(minstd::chrono::microseconds) override
        {
            return false;
        }

        void SetActivityListener(NetworkActivityListener *) override
        {
        }

        const uint8_t *Take(size_t &length)
        {
            if (taken >= count)
            {
                return nullptr;
            }

            length = lengths[taken];

            return frames[taken++];
        }

        uint32_t Pending() const
        {
            return count - taken;
        }

        uint8_t frames[CAPACITY][ETHERNET_MAX_FRAME];
        size_t lengths[CAPACITY];
        uint32_t count = 0;
        uint32_t taken = 0;
    };

    struct SentDatagram
    {
        MACAddress destination_mac;
        IPv4Address source;
        IPv4Address destination;
        UdpDatagram udp;
    };

    //  The UDP datagram in a frame the stack sent, its checksums checked.

    bool ParseSentUdp(const uint8_t *frame, size_t length, SentDatagram &sent)
    {
        EthernetHeader ethernet;
        IPv4Header ip;

        if (!ParseEthernetHeader(frame, length, ethernet) || (ethernet.ethertype != ETHERTYPE_IPV4) || (ethernet.source != HOST_MAC) ||
            (ParseIPv4Header(frame + ETHERNET_HEADER_SIZE, length - ETHERNET_HEADER_SIZE, ip) != IPv4ParseResult::SUCCESS) ||
            (ip.protocol != IP_PROTOCOL_UDP))
        {
            return false;
        }

        sent.destination_mac = ethernet.destination;
        sent.source = ip.source;
        sent.destination = ip.destination;

        return ParseUdpDatagram(frame + ETHERNET_HEADER_SIZE + ip.header_length, ip.total_length - ip.header_length, ip.source,
                                ip.destination, sent.udp);
    }

    //  A UDP frame from the server's MAC to the host.

    size_t UdpFrame(uint8_t *frame, const MACAddress &destination_mac, IPv4Address source, IPv4Address destination, uint16_t source_port,
                    uint16_t destination_port, const uint8_t *payload, size_t payload_length)
    {
        uint8_t *udp = frame + ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE;

        memcpy(udp + UDP_HEADER_SIZE, payload, payload_length);

        const size_t udp_length = WriteUdpHeader(udp, source, destination, source_port, destination_port, payload_length);

        WriteEthernetHeader(frame, destination_mac, SERVER_MAC, ETHERTYPE_IPV4);
        WriteIPv4Header(frame + ETHERNET_HEADER_SIZE, IP_PROTOCOL_UDP, source, destination, udp_length, 99, 64);

        return ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + udp_length;
    }

    size_t DhcpFrame(uint8_t *frame, const DhcpMessage &reply, IPv4Address destination)
    {
        uint8_t message[DHCP_MAX_MESSAGE];
        const size_t length = WriteDhcpMessage(message, reply);
        const MACAddress mac = destination.IsBroadcast() ? ETHERNET_BROADCAST : HOST_MAC;

        return UdpFrame(frame, mac, SERVER, destination, DHCP_SERVER_PORT, DHCP_CLIENT_PORT, message, length);
    }

    //  An answer to a query for 'name' with id 'id': an A record, or a name error.

    size_t DnsResponse(uint8_t *data, uint16_t id, const char *name, bool found, IPv4Address address, uint32_t ttl)
    {
        const size_t question = WriteDnsQuery(data, id, name);

        StoreBE16(data + 2, found ? 0x8180 : 0x8183);
        StoreBE16(data + 6, found ? 1 : 0);

        if (!found)
        {
            return question;
        }

        uint8_t *record = data + question;

        StoreBE16(record, 0xC00C);
        StoreBE16(record + 2, 1);
        StoreBE16(record + 4, 1);
        StoreBE32(record + 6, ttl);
        StoreBE16(record + 10, 4);
        address.Store(record + 12);

        return question + 16;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UdpDatagramTests)
    {};
#pragma GCC diagnostic pop

    TEST(UdpDatagramTests, WrittenDatagramsParseBackWithTheirPorts)
    {
        uint8_t data[UDP_HEADER_SIZE + 64];
        UdpDatagram datagram;

        for (size_t length = 0; length <= 64; length += 7)
        {
            for (size_t i = 0; i < length; i++)
            {
                data[UDP_HEADER_SIZE + i] = static_cast<uint8_t>(i * 13);
            }

            const size_t total = WriteUdpHeader(data, HOST, SERVER, 49152, 7, length);

            CHECK_EQUAL(UDP_HEADER_SIZE + length, total);
            CHECK_TRUE(ParseUdpDatagram(data, total, HOST, SERVER, datagram));
            CHECK_EQUAL(49152, datagram.source_port);
            CHECK_EQUAL(7, datagram.destination_port);
            CHECK_EQUAL(length, datagram.payload_length);
            POINTERS_EQUAL(data + UDP_HEADER_SIZE, datagram.payload);
        }
    }

    TEST(UdpDatagramTests, ChecksumCoversThePseudoHeader)
    {
        uint8_t data[UDP_HEADER_SIZE + 4] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4};
        UdpDatagram datagram;

        const size_t total = WriteUdpHeader(data, HOST, SERVER, 1000, 2000, 4);

        CHECK_FALSE(ParseUdpDatagram(data, total, OTHER, SERVER, datagram));
        CHECK_FALSE(ParseUdpDatagram(data, total, HOST, OTHER, datagram));

        data[UDP_HEADER_SIZE] ^= 0x01;
        CHECK_FALSE(ParseUdpDatagram(data, total, HOST, SERVER, datagram));
    }

    TEST(UdpDatagramTests, AbsentChecksumIsAcceptedAndComputedZeroIsSentAsOnes)
    {
        uint8_t data[UDP_HEADER_SIZE + 2];
        UdpDatagram datagram;

        WriteUdpHeader(data, HOST, SERVER, 1000, 2000, 2);
        StoreBE16(data + 6, 0);
        CHECK_TRUE(ParseUdpDatagram(data, sizeof(data), OTHER, OTHER, datagram));

        bool found = false;

        for (uint32_t value = 0; (value <= 0xFFFF) && !found; value++)
        {
            StoreBE16(data + UDP_HEADER_SIZE, static_cast<uint16_t>(value));
            WriteUdpHeader(data, HOST, SERVER, 1000, 2000, 2);
            found = (LoadBE16(data + 6) == 0xFFFF);
        }

        CHECK_TRUE(found);
        CHECK_TRUE(ParseUdpDatagram(data, sizeof(data), HOST, SERVER, datagram));
    }

    TEST(UdpDatagramTests, LengthFieldMustFitTheData)
    {
        uint8_t data[UDP_HEADER_SIZE + 8] = {};
        UdpDatagram datagram;

        const size_t total = WriteUdpHeader(data, HOST, SERVER, 1, 2, 8);

        CHECK_FALSE(ParseUdpDatagram(data, UDP_HEADER_SIZE - 1, HOST, SERVER, datagram));
        CHECK_FALSE(ParseUdpDatagram(data, total - 1, HOST, SERVER, datagram));

        StoreBE16(data + 4, 7);
        StoreBE16(data + 6, 0);
        CHECK_FALSE(ParseUdpDatagram(data, total, HOST, SERVER, datagram));

        //  Link padding past the length field is ignored.

        WriteUdpHeader(data, HOST, SERVER, 1, 2, 4);
        CHECK_TRUE(ParseUdpDatagram(data, sizeof(data), HOST, SERVER, datagram));
        CHECK_EQUAL(4, datagram.payload_length);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DhcpMessageTests)
    {
        uint8_t data[DHCP_MAX_MESSAGE];
        DhcpMessage parsed;
    };
#pragma GCC diagnostic pop

    TEST(DhcpMessageTests, EveryOptionWrittenParsesBack)
    {
        DhcpMessage reply = Reply(DhcpMessageType::ACK, 0x12345678);

        reply.flags = DHCP_FLAG_BROADCAST;
        reply.client_address = OTHER;
        reply.requested_address = HOST;
        reply.renewal_seconds = 1000;
        reply.rebinding_seconds = 2000;

        const size_t length = WriteDhcpMessage(data, reply);

        CHECK_TRUE(length <= DHCP_MAX_MESSAGE);
        CHECK_TRUE(ParseDhcpMessage(data, length, parsed));
        CHECK_EQUAL(DHCP_BOOTREPLY, parsed.op);
        CHECK_EQUAL(0x12345678, parsed.xid);
        CHECK_EQUAL(DHCP_FLAG_BROADCAST, parsed.flags);
        CHECK_TRUE(parsed.client_address == OTHER);
        CHECK_TRUE(parsed.your_address == HOST);
        CHECK_TRUE(parsed.client_hardware == HOST_MAC);
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::ACK), static_cast<int>(parsed.type));
        CHECK_TRUE(parsed.server_identifier == SERVER);
        CHECK_TRUE(parsed.requested_address == HOST);
        CHECK_TRUE(parsed.subnet_mask == MASK_24);
        CHECK_TRUE(parsed.router == SERVER);
        CHECK_TRUE(parsed.dns_server == SERVER);
        CHECK_EQUAL(3600, parsed.lease_seconds);
        CHECK_EQUAL(1000, parsed.renewal_seconds);
        CHECK_EQUAL(2000, parsed.rebinding_seconds);
    }

    TEST(DhcpMessageTests, ClientMessagesAskForTheirParametersAndMeetBootpsMinimum)
    {
        DhcpMessage discover;
        uint8_t option_length = 0;

        discover.op = DHCP_BOOTREQUEST;
        discover.client_hardware = HOST_MAC;
        discover.type = DhcpMessageType::DISCOVER;

        const size_t length = WriteDhcpMessage(data, discover);

        CHECK_EQUAL(300, length);

        const uint8_t *parameters = FindOption(data, length, 55, option_length);

        CHECK_TRUE(parameters != nullptr);
        CHECK_EQUAL(6, option_length);

        const uint8_t *identifier = FindOption(data, length, 61, option_length);

        CHECK_TRUE(identifier != nullptr);
        CHECK_EQUAL(7, option_length);
        CHECK_EQUAL(1, identifier[0]);
        CHECK_EQUAL(0, memcmp(identifier + 1, HOST_MAC.Bytes(), 6));

        discover.type = DhcpMessageType::RELEASE;
        CHECK_TRUE(FindOption(data, WriteDhcpMessage(data, discover), 55, option_length) == nullptr);
    }

    TEST(DhcpMessageTests, MalformedMessagesAreRefused)
    {
        const DhcpMessage reply = Reply(DhcpMessageType::OFFER, 1);
        const size_t length = WriteDhcpMessage(data, reply);

        CHECK_FALSE(ParseDhcpMessage(data, DHCP_MIN_MESSAGE - 1, parsed));

        data[DHCP_FIXED_SIZE] ^= 0xFF;
        CHECK_FALSE(ParseDhcpMessage(data, length, parsed));
        data[DHCP_FIXED_SIZE] ^= 0xFF;

        data[1] = 6;
        CHECK_FALSE(ParseDhcpMessage(data, length, parsed));
        data[1] = 1;

        data[2] = 8;
        CHECK_FALSE(ParseDhcpMessage(data, length, parsed));
        data[2] = 6;

        CHECK_TRUE(ParseDhcpMessage(data, length, parsed));

        //  The message type is the first option: an option running past the end, and a missing or impossible type.

        CHECK_FALSE(ParseDhcpMessage(data, DHCP_MIN_MESSAGE + 2, parsed));

        data[DHCP_MIN_MESSAGE + 2] = 0;
        CHECK_FALSE(ParseDhcpMessage(data, length, parsed));
        data[DHCP_MIN_MESSAGE + 2] = 9;
        CHECK_FALSE(ParseDhcpMessage(data, length, parsed));

        data[DHCP_MIN_MESSAGE] = 255;
        CHECK_FALSE(ParseDhcpMessage(data, length, parsed));
    }

    TEST(DhcpMessageTests, FirstInstanceOfAnOptionCounts)
    {
        const size_t length = WriteDhcpMessage(data, Reply(DhcpMessageType::ACK, 1));
        uint8_t option_length = 0;
        uint8_t *router = const_cast<uint8_t *>(FindOption(data, length, 3, option_length));

        CHECK_TRUE(router != nullptr);

        //  A second router option, past the first, before the end.

        uint8_t *end = data + length - 1;

        while (*end != 255)
        {
            end--;
        }

        end[0] = 3;
        end[1] = 4;
        OTHER.Store(end + 2);
        end[6] = 255;

        CHECK_TRUE(ParseDhcpMessage(data, static_cast<size_t>(end - data) + 7, parsed));
        CHECK_TRUE(parsed.router == SERVER);
    }

    TEST(DhcpMessageTests, PrefixLengthComesOnlyFromContiguousMasks)
    {
        CHECK_EQUAL(8, PrefixLengthOf(IPv4Address(255, 0, 0, 0)));
        CHECK_EQUAL(20, PrefixLengthOf(IPv4Address(255, 255, 240, 0)));
        CHECK_EQUAL(24, PrefixLengthOf(MASK_24));
        CHECK_EQUAL(30, PrefixLengthOf(IPv4Address(255, 255, 255, 252)));
        CHECK_EQUAL(0, PrefixLengthOf(IPv4Address(255, 255, 255, 254)));
        CHECK_EQUAL(0, PrefixLengthOf(IPv4Address::Broadcast()));
        CHECK_EQUAL(0, PrefixLengthOf(IPv4Address()));
        CHECK_EQUAL(0, PrefixLengthOf(IPv4Address(255, 0, 255, 0)));
    }

    TEST(DhcpMessageTests, MutatedMessagesNeverReadPastTheirEnd)
    {
        const size_t length = WriteDhcpMessage(data, Reply(DhcpMessageType::ACK, 7));
        uint8_t mutated[DHCP_MAX_MESSAGE];

        for (uint32_t round = 0; round < 5000; round++)
        {
            memcpy(mutated, data, length);

            for (uint32_t flips = 1 + NextRandom() % 8; flips > 0; flips--)
            {
                mutated[DHCP_MIN_MESSAGE + NextRandom() % (length - DHCP_MIN_MESSAGE)] = static_cast<uint8_t>(NextRandom());
            }

            const size_t cut = DHCP_MIN_MESSAGE + NextRandom() % (length - DHCP_MIN_MESSAGE + 1);

            ParseDhcpMessage(mutated, cut, parsed);
        }
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DhcpClientTests)
    {
        DhcpClient client;
        RecordingSender sender;

        //  To BOUND at 'now' with a lease of 'seconds'.

        void Lease(uint64_t now, uint32_t seconds = 3600)
        {
            client.Start(HOST_MAC, 42, now, sender);
            client.Input(Reply(DhcpMessageType::OFFER, sender.Last().xid), now, sender);
            CHECK_EQUAL(static_cast<int>(Event::LEASED), static_cast<int>(client.Input(Reply(DhcpMessageType::ACK, sender.Last().xid, HOST, seconds), now, sender)));
        }
    };
#pragma GCC diagnostic pop

    TEST(DhcpClientTests, DiscoverOfferRequestAckLeasesTheAddress)
    {
        client.Start(HOST_MAC, 42, 1000, sender);

        CHECK_EQUAL(1, sender.count);
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::DISCOVER), static_cast<int>(sender.messages[0].type));
        CHECK_EQUAL(DHCP_BOOTREQUEST, sender.messages[0].op);
        CHECK_EQUAL(DHCP_FLAG_BROADCAST, sender.messages[0].flags);
        CHECK_TRUE(sender.messages[0].client_hardware == HOST_MAC);
        CHECK_TRUE(sender.sources[0].IsUnspecified());
        CHECK_TRUE(sender.destinations[0].IsBroadcast());

        const uint32_t xid = sender.messages[0].xid;

        CHECK_EQUAL(static_cast<int>(Event::NONE), static_cast<int>(client.Input(Reply(DhcpMessageType::OFFER, xid), 1100, sender)));
        CHECK_EQUAL(static_cast<int>(State::REQUESTING), static_cast<int>(client.GetState()));
        CHECK_EQUAL(2, sender.count);
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::REQUEST), static_cast<int>(sender.messages[1].type));
        CHECK_EQUAL(xid, sender.messages[1].xid);
        CHECK_TRUE(sender.messages[1].requested_address == HOST);
        CHECK_TRUE(sender.messages[1].server_identifier == SERVER);
        CHECK_TRUE(sender.messages[1].client_address.IsUnspecified());
        CHECK_TRUE(sender.destinations[1].IsBroadcast());

        CHECK_EQUAL(static_cast<int>(Event::LEASED), static_cast<int>(client.Input(Reply(DhcpMessageType::ACK, xid), 1200, sender)));
        CHECK_EQUAL(static_cast<int>(State::BOUND), static_cast<int>(client.GetState()));

        const DhcpClient::Lease &lease = client.CurrentLease();

        CHECK_TRUE(lease.address == HOST);
        CHECK_EQUAL(24, lease.prefix_length);
        CHECK_TRUE(lease.gateway == SERVER);
        CHECK_TRUE(lease.dns_server == SERVER);
        CHECK_TRUE(lease.server == SERVER);
        CHECK_EQUAL(1200 + 1800000, lease.renew_ms);
        CHECK_EQUAL(1200 + 3150000, lease.rebind_ms);
        CHECK_EQUAL(1200 + 3600000, lease.expires_ms);
        CHECK_EQUAL(lease.renew_ms, client.NextDeadline());
        CHECK_EQUAL(1, client.Counts().leases);
    }

    TEST(DhcpClientTests, DiscoverRetriesBackOffToSixtyFourSecondsWithJitter)
    {
        client.Start(HOST_MAC, 42, 0, sender);

        uint64_t now = 0;
        const uint64_t base[] = {4000, 8000, 16000, 32000, 64000, 64000, 64000};

        for (uint64_t expected : base)
        {
            const uint64_t deadline = client.NextDeadline();

            CHECK_TRUE(deadline >= now + expected - DhcpClient::RETRY_JITTER_MS);
            CHECK_TRUE(deadline <= now + expected + DhcpClient::RETRY_JITTER_MS);

            const uint32_t sent = sender.count;

            client.Poll(deadline - 1, sender);
            CHECK_EQUAL(sent, sender.count);

            now = deadline;
            client.Poll(now, sender);
            CHECK_EQUAL(sent + 1, sender.count);
            CHECK_EQUAL(static_cast<int>(DhcpMessageType::DISCOVER), static_cast<int>(sender.Last().type));
        }

        CHECK_EQUAL(8, client.Counts().discovers);
    }

    TEST(DhcpClientTests, RepliesToAnotherClientOrTransactionAreIgnored)
    {
        client.Start(HOST_MAC, 42, 0, sender);

        const uint32_t xid = sender.Last().xid;
        DhcpMessage wrong_xid = Reply(DhcpMessageType::OFFER, xid + 1);
        DhcpMessage wrong_client = Reply(DhcpMessageType::OFFER, xid);
        DhcpMessage request = Reply(DhcpMessageType::OFFER, xid);
        DhcpMessage no_server = Reply(DhcpMessageType::OFFER, xid);
        DhcpMessage broadcast_offer = Reply(DhcpMessageType::OFFER, xid, IPv4Address::Broadcast());

        wrong_client.client_hardware = SERVER_MAC;
        request.op = DHCP_BOOTREQUEST;
        no_server.server_identifier = IPv4Address();

        const DhcpMessage *ignored[] = {&wrong_xid, &wrong_client, &request, &no_server, &broadcast_offer};

        for (const DhcpMessage *message : ignored)
        {
            CHECK_EQUAL(static_cast<int>(Event::NONE), static_cast<int>(client.Input(*message, 10, sender)));
        }

        CHECK_EQUAL(static_cast<int>(State::SELECTING), static_cast<int>(client.GetState()));
        CHECK_EQUAL(1, sender.count);
        CHECK_EQUAL(5, client.Counts().ignored);

        //  An ACK while selecting is ignored too.

        client.Input(Reply(DhcpMessageType::ACK, xid), 10, sender);
        CHECK_EQUAL(static_cast<int>(State::SELECTING), static_cast<int>(client.GetState()));
    }

    TEST(DhcpClientTests, RequestingStartsOverOnNakOrAfterFourRequests)
    {
        client.Start(HOST_MAC, 42, 0, sender);
        client.Input(Reply(DhcpMessageType::OFFER, sender.Last().xid), 0, sender);

        CHECK_EQUAL(static_cast<int>(Event::NONE), static_cast<int>(client.Input(Reply(DhcpMessageType::NAK, sender.Last().xid), 5, sender)));
        CHECK_EQUAL(static_cast<int>(State::SELECTING), static_cast<int>(client.GetState()));
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::DISCOVER), static_cast<int>(sender.Last().type));
        CHECK_EQUAL(1, client.Counts().naks);

        client.Input(Reply(DhcpMessageType::OFFER, sender.Last().xid), 10, sender);

        uint32_t requests = 1;

        while (client.GetState() == State::REQUESTING)
        {
            client.Poll(client.NextDeadline(), sender);

            if (sender.Last().type == DhcpMessageType::REQUEST)
            {
                requests++;
            }
        }

        CHECK_EQUAL(DhcpClient::MAX_REQUESTS, requests);
        CHECK_EQUAL(static_cast<int>(State::SELECTING), static_cast<int>(client.GetState()));
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::DISCOVER), static_cast<int>(sender.Last().type));
    }

    TEST(DhcpClientTests, RenewsWithTheServerAtT1AndRebindsByBroadcastAtT2)
    {
        Lease(0);

        const DhcpClient::Lease lease = client.CurrentLease();

        client.Poll(lease.renew_ms, sender);
        CHECK_EQUAL(static_cast<int>(State::RENEWING), static_cast<int>(client.GetState()));
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::REQUEST), static_cast<int>(sender.Last().type));
        CHECK_TRUE(sender.Last().client_address == HOST);
        CHECK_TRUE(sender.Last().requested_address.IsUnspecified());
        CHECK_TRUE(sender.Last().server_identifier.IsUnspecified());
        CHECK_EQUAL(0, sender.Last().flags);
        CHECK_TRUE(sender.sources[sender.count - 1] == HOST);
        CHECK_TRUE(sender.destinations[sender.count - 1] == SERVER);

        //  Half the 1,350 s left to T2.

        CHECK_EQUAL(lease.renew_ms + 675000, client.NextDeadline());

        client.Poll(lease.rebind_ms, sender);
        CHECK_EQUAL(static_cast<int>(State::REBINDING), static_cast<int>(client.GetState()));
        CHECK_TRUE(sender.destinations[sender.count - 1].IsBroadcast());
        CHECK_TRUE(sender.sources[sender.count - 1] == HOST);

        const uint32_t xid = sender.Last().xid;

        CHECK_EQUAL(static_cast<int>(Event::RENEWED), static_cast<int>(client.Input(Reply(DhcpMessageType::ACK, xid), lease.rebind_ms + 10, sender)));
        CHECK_EQUAL(static_cast<int>(State::BOUND), static_cast<int>(client.GetState()));
        CHECK_EQUAL(lease.rebind_ms + 10 + 1800000, client.CurrentLease().renew_ms);
        CHECK_EQUAL(1, client.Counts().renewals);
    }

    TEST(DhcpClientTests, RenewalRetriesNoMoreThanOnceAMinute)
    {
        Lease(0, 100);

        //  T1 50 s, T2 87.5 s: half the 37.5 s left is under a minute, so the next try is at T2.

        client.Poll(50000, sender);
        CHECK_EQUAL(87500, client.NextDeadline());

        client.Poll(87500, sender);
        CHECK_EQUAL(static_cast<int>(State::REBINDING), static_cast<int>(client.GetState()));
        CHECK_EQUAL(100000, client.NextDeadline());
    }

    TEST(DhcpClientTests, ExpiryAndNakLoseTheLeaseAndStartOver)
    {
        Lease(0, 100);

        client.Poll(50000, sender);
        client.Poll(87500, sender);

        CHECK_EQUAL(static_cast<int>(Event::LOST), static_cast<int>(client.Poll(100000, sender)));
        CHECK_EQUAL(static_cast<int>(State::SELECTING), static_cast<int>(client.GetState()));
        CHECK_TRUE(client.CurrentLease().address.IsUnspecified());
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::DISCOVER), static_cast<int>(sender.Last().type));

        Lease(200000, 100);
        client.Poll(250000, sender);

        CHECK_EQUAL(static_cast<int>(Event::LOST), static_cast<int>(client.Input(Reply(DhcpMessageType::NAK, sender.Last().xid), 250010, sender)));
        CHECK_EQUAL(static_cast<int>(State::SELECTING), static_cast<int>(client.GetState()));
        CHECK_EQUAL(1, client.Counts().losses);
    }

    TEST(DhcpClientTests, RenewalToAnotherAddressIsANewLease)
    {
        Lease(0);
        client.Poll(client.NextDeadline(), sender);

        CHECK_EQUAL(static_cast<int>(Event::LEASED), static_cast<int>(client.Input(Reply(DhcpMessageType::ACK, sender.Last().xid, OTHER), 1, sender)));
        CHECK_TRUE(client.CurrentLease().address == OTHER);
    }

    TEST(DhcpClientTests, ServerTimesAreUsedOnlyWhenConsistent)
    {
        client.Start(HOST_MAC, 42, 0, sender);
        client.Input(Reply(DhcpMessageType::OFFER, sender.Last().xid), 0, sender);

        DhcpMessage ack = Reply(DhcpMessageType::ACK, sender.Last().xid, HOST, 1000);

        ack.renewal_seconds = 100;
        ack.rebinding_seconds = 200;
        client.Input(ack, 0, sender);
        CHECK_EQUAL(100000, client.CurrentLease().renew_ms);
        CHECK_EQUAL(200000, client.CurrentLease().rebind_ms);

        client.Start(HOST_MAC, 42, 0, sender);
        client.Input(Reply(DhcpMessageType::OFFER, sender.Last().xid), 0, sender);

        ack = Reply(DhcpMessageType::ACK, sender.Last().xid, HOST, 1000);
        ack.renewal_seconds = 300;
        ack.rebinding_seconds = 200;
        client.Input(ack, 0, sender);
        CHECK_EQUAL(500000, client.CurrentLease().renew_ms);
        CHECK_EQUAL(875000, client.CurrentLease().rebind_ms);
    }

    TEST(DhcpClientTests, InfiniteLeaseHasNoDeadline)
    {
        Lease(0, DHCP_INFINITE_LEASE);

        CHECK_EQUAL(DhcpClient::NO_DEADLINE, client.NextDeadline());
        CHECK_EQUAL(static_cast<int>(Event::NONE), static_cast<int>(client.Poll(1000000000000ULL, sender)));
        CHECK_EQUAL(static_cast<int>(State::BOUND), static_cast<int>(client.GetState()));
    }

    TEST(DhcpClientTests, UnusableAcksAreIgnoredAndBadOptionsDropped)
    {
        client.Start(HOST_MAC, 42, 0, sender);
        client.Input(Reply(DhcpMessageType::OFFER, sender.Last().xid), 0, sender);

        const uint32_t xid = sender.Last().xid;
        DhcpMessage no_lease = Reply(DhcpMessageType::ACK, xid);

        no_lease.lease_seconds = 0;
        CHECK_EQUAL(static_cast<int>(Event::NONE), static_cast<int>(client.Input(no_lease, 0, sender)));
        CHECK_EQUAL(static_cast<int>(State::REQUESTING), static_cast<int>(client.GetState()));

        CHECK_EQUAL(static_cast<int>(Event::NONE), static_cast<int>(client.Input(Reply(DhcpMessageType::ACK, xid, OTHER), 0, sender)));

        //  A router off the subnet and a broadcast DNS server are dropped; no mask means the classful one.

        DhcpMessage ack = Reply(DhcpMessageType::ACK, xid);

        ack.router = IPv4Address(192, 168, 1, 1);
        ack.dns_server = IPv4Address::Broadcast();
        ack.subnet_mask = IPv4Address();
        CHECK_EQUAL(static_cast<int>(Event::LEASED), static_cast<int>(client.Input(ack, 0, sender)));
        CHECK_TRUE(client.CurrentLease().gateway.IsUnspecified());
        CHECK_TRUE(client.CurrentLease().dns_server.IsUnspecified());
        CHECK_EQUAL(8, client.CurrentLease().prefix_length);
    }

    TEST(DhcpClientTests, ReleaseGoesToTheServerOnlyWithALease)
    {
        client.Start(HOST_MAC, 42, 0, sender);
        client.Release(sender);
        CHECK_EQUAL(1, sender.count);
        CHECK_EQUAL(static_cast<int>(State::STOPPED), static_cast<int>(client.GetState()));

        Lease(0);
        client.Release(sender);

        CHECK_EQUAL(static_cast<int>(DhcpMessageType::RELEASE), static_cast<int>(sender.Last().type));
        CHECK_TRUE(sender.Last().client_address == HOST);
        CHECK_TRUE(sender.Last().server_identifier == SERVER);
        CHECK_TRUE(sender.destinations[sender.count - 1] == SERVER);
        CHECK_EQUAL(static_cast<int>(State::STOPPED), static_cast<int>(client.GetState()));
        CHECK_EQUAL(DhcpClient::NO_DEADLINE, client.NextDeadline());

        //  A stopped client takes nothing.

        CHECK_EQUAL(static_cast<int>(Event::NONE), static_cast<int>(client.Input(Reply(DhcpMessageType::ACK, sender.Last().xid), 0, sender)));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DnsNameTests)
    {
        char normalized[DNS_NAME_BUFFER_SIZE];
    };
#pragma GCC diagnostic pop

    TEST(DnsNameTests, NamesAreLowerCasedWithoutTheTrailingDot)
    {
        CHECK_TRUE(NormalizeDnsName("Peer.TNIC.", normalized));
        STRCMP_EQUAL("peer.tnic", normalized);
        CHECK_TRUE(NormalizeDnsName("a-1.b2.example", normalized));
        STRCMP_EQUAL("a-1.b2.example", normalized);
        CHECK_TRUE(NormalizeDnsName("localhost", normalized));
        CHECK_TRUE(NormalizeDnsName("1.2.3.x4", normalized));
    }

    TEST(DnsNameTests, MalformedNamesAndAddressesAreRefused)
    {
        CHECK_FALSE(NormalizeDnsName(nullptr, normalized));
        CHECK_FALSE(NormalizeDnsName("", normalized));
        CHECK_FALSE(NormalizeDnsName(".", normalized));
        CHECK_FALSE(NormalizeDnsName(".peer", normalized));
        CHECK_FALSE(NormalizeDnsName("bad..name", normalized));
        CHECK_FALSE(NormalizeDnsName("under_score.tnic", normalized));
        CHECK_FALSE(NormalizeDnsName("sp ace.tnic", normalized));
        CHECK_FALSE(NormalizeDnsName("10.0.2", normalized));
        CHECK_FALSE(NormalizeDnsName("10.0.2.2", normalized));
        CHECK_FALSE(NormalizeDnsName("host.123.", normalized));
    }

    TEST(DnsNameTests, LabelAndNameLengthsAreBounded)
    {
        char name[300];

        memset(name, 'a', 63);
        strlcpy(name + 63, ".tnic", sizeof(name) - 63);
        CHECK_TRUE(NormalizeDnsName(name, normalized));

        memset(name, 'a', 64);
        strlcpy(name + 64, ".tnic", sizeof(name) - 64);
        CHECK_FALSE(NormalizeDnsName(name, normalized));

        //  Four labels of 62 and one of 1: 4 * 63 + 1 = 253 characters with the dots.

        size_t at = 0;

        for (uint32_t label = 0; label < 4; label++)
        {
            memset(name + at, 'b', 62);
            at += 62;
            name[at++] = '.';
        }

        name[at++] = 'c';
        name[at] = '\0';
        CHECK_EQUAL(253, at);
        CHECK_TRUE(NormalizeDnsName(name, normalized));

        name[at++] = 'c';
        name[at] = '\0';
        CHECK_FALSE(NormalizeDnsName(name, normalized));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DnsMessageTests)
    {
        uint8_t data[512];
        DnsAnswer answer;
    };
#pragma GCC diagnostic pop

    TEST(DnsMessageTests, QueryCarriesOneQuestionForAnARecord)
    {
        const uint8_t expected[] = {0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0, 4, 'p', 'e', 'e', 'r', 4, 't', 'n', 'i', 'c', 0, 0, 1, 0, 1};

        CHECK_EQUAL(sizeof(expected), WriteDnsQuery(data, 0x1234, "peer.tnic"));
        CHECK_EQUAL(0, memcmp(expected, data, sizeof(expected)));
    }

    TEST(DnsMessageTests, AnswerIsFoundThroughACompressedName)
    {
        const size_t length = DnsResponse(data, 7, "peer.tnic", true, SERVER, 60);

        CHECK_EQUAL(static_cast<int>(DnsResponseResult::ADDRESS), static_cast<int>(ParseDnsResponse(data, length, 7, "peer.tnic", answer)));
        CHECK_TRUE(answer.address == SERVER);
        CHECK_EQUAL(60, answer.ttl_seconds);
    }

    TEST(DnsMessageTests, CnameChainIsFollowedInAnyOrderWithTheSmallestTtl)
    {
        //  www.tnic CNAME host.tnic (TTL 30), then host.tnic A 10.0.2.7 (TTL 300) -- written A first.

        size_t at = WriteDnsQuery(data, 9, "www.tnic");

        StoreBE16(data + 2, 0x8180);
        StoreBE16(data + 6, 2);

        const size_t a_record = at;

        data[at++] = 4;
        memcpy(data + at, "host", 4);
        at += 4;
        StoreBE16(data + at, 0xC000 | 16); //  "tnic" in the question
        at += 2;
        StoreBE16(data + at, 1);
        StoreBE16(data + at + 2, 1);
        StoreBE32(data + at + 4, 300);
        StoreBE16(data + at + 8, 4);
        OTHER.Store(data + at + 10);
        at += 14;

        StoreBE16(data + at, 0xC00C); //  www.tnic
        StoreBE16(data + at + 2, 5);
        StoreBE16(data + at + 4, 1);
        StoreBE32(data + at + 6, 30);
        StoreBE16(data + at + 10, 2);
        StoreBE16(data + at + 12, static_cast<uint16_t>(0xC000 | a_record));
        at += 14;

        CHECK_EQUAL(static_cast<int>(DnsResponseResult::ADDRESS), static_cast<int>(ParseDnsResponse(data, at, 9, "www.tnic", answer)));
        CHECK_TRUE(answer.address == OTHER);
        CHECK_EQUAL(30, answer.ttl_seconds);
    }

    TEST(DnsMessageTests, ErrorsAndEmptyAnswersAreReported)
    {
        size_t length = DnsResponse(data, 7, "nowhere.tnic", false, SERVER, 0);

        CHECK_EQUAL(static_cast<int>(DnsResponseResult::NO_ADDRESS), static_cast<int>(ParseDnsResponse(data, length, 7, "nowhere.tnic", answer)));

        StoreBE16(data + 2, 0x8182);
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::SERVER_FAILED), static_cast<int>(ParseDnsResponse(data, length, 7, "nowhere.tnic", answer)));

        StoreBE16(data + 2, 0x8180);
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::NO_ADDRESS), static_cast<int>(ParseDnsResponse(data, length, 7, "nowhere.tnic", answer)));

        //  An A record for another name answers nothing.

        length = DnsResponse(data, 7, "peer.tnic", true, SERVER, 60);
        data[13] = 'b';
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::NOT_OURS), static_cast<int>(ParseDnsResponse(data, length, 7, "peer.tnic", answer)));
    }

    TEST(DnsMessageTests, ResponsesToOtherQueriesAreNotOurs)
    {
        const size_t length = DnsResponse(data, 7, "peer.tnic", true, SERVER, 60);

        CHECK_EQUAL(static_cast<int>(DnsResponseResult::NOT_OURS), static_cast<int>(ParseDnsResponse(data, length, 8, "peer.tnic", answer)));
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::NOT_OURS), static_cast<int>(ParseDnsResponse(data, length, 7, "other.tnic", answer)));

        StoreBE16(data + 2, 0x0100);
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::NOT_OURS), static_cast<int>(ParseDnsResponse(data, length, 7, "peer.tnic", answer)));

        StoreBE16(data + 2, 0x8180);
        StoreBE16(data + 4, 2);
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::NOT_OURS), static_cast<int>(ParseDnsResponse(data, length, 7, "peer.tnic", answer)));
    }

    TEST(DnsMessageTests, LoopsAndTruncationsAreMalformed)
    {
        size_t length = DnsResponse(data, 7, "peer.tnic", true, SERVER, 60);

        for (size_t cut = 0; cut < length; cut++)
        {
            const DnsResponseResult result = ParseDnsResponse(data, cut, 7, "peer.tnic", answer);

            CHECK_TRUE((result == DnsResponseResult::MALFORMED) || (result == DnsResponseResult::NOT_OURS));
        }

        //  The answer's name points at itself.

        const size_t record = length - 16;

        StoreBE16(data + record, static_cast<uint16_t>(0xC000 | record));
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::MALFORMED), static_cast<int>(ParseDnsResponse(data, length, 7, "peer.tnic", answer)));

        //  A record whose data runs past the message.

        length = DnsResponse(data, 7, "peer.tnic", true, SERVER, 60);
        StoreBE16(data + length - 6, 40);
        CHECK_EQUAL(static_cast<int>(DnsResponseResult::MALFORMED), static_cast<int>(ParseDnsResponse(data, length, 7, "peer.tnic", answer)));
    }

    TEST(DnsMessageTests, MutatedResponsesNeverReadPastTheirEnd)
    {
        const size_t length = DnsResponse(data, 7, "peer.tnic", true, SERVER, 60);
        uint8_t mutated[512];

        for (uint32_t round = 0; round < 20000; round++)
        {
            memcpy(mutated, data, length);

            for (uint32_t flips = 1 + NextRandom() % 6; flips > 0; flips--)
            {
                mutated[NextRandom() % length] = static_cast<uint8_t>(NextRandom());
            }

            ParseDnsResponse(mutated, 1 + NextRandom() % length, 7, "peer.tnic", answer);
        }
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DnsCacheTests)
    {
        DnsCache cache;
        IPv4Address address;
    };
#pragma GCC diagnostic pop

    TEST(DnsCacheTests, EntriesLastTheirTtlCappedAtADay)
    {
        cache.Insert("peer.tnic", SERVER, 60, 1000);

        CHECK_TRUE(cache.Lookup("peer.tnic", 60999, address));
        CHECK_TRUE(address == SERVER);
        CHECK_FALSE(cache.Lookup("peer.tnic", 61000, address));
        CHECK_FALSE(cache.Lookup("other.tnic", 1000, address));

        cache.Insert("zero.tnic", SERVER, 0, 1000);
        CHECK_FALSE(cache.Lookup("zero.tnic", 1000, address));

        cache.Insert("long.tnic", SERVER, 0xFFFFFFFF, 0);
        CHECK_TRUE(cache.Lookup("long.tnic", 86399999, address));
        CHECK_FALSE(cache.Lookup("long.tnic", 86400000, address));
    }

    TEST(DnsCacheTests, ReinsertingANameReplacesIt)
    {
        cache.Insert("peer.tnic", SERVER, 60, 0);
        cache.Insert("peer.tnic", OTHER, 60, 0);

        CHECK_TRUE(cache.Lookup("peer.tnic", 0, address));
        CHECK_TRUE(address == OTHER);

        cache.Clear();
        CHECK_FALSE(cache.Lookup("peer.tnic", 0, address));
    }

    TEST(DnsCacheTests, FullCacheEvictsTheEntryExpiringFirst)
    {
        char name[16] = "hostNN.tnic";

        for (uint32_t i = 0; i < DnsCache::ENTRIES; i++)
        {
            name[4] = static_cast<char>('a' + i / 10);
            name[5] = static_cast<char>('0' + i % 10);
            cache.Insert(name, IPv4Address(10, 0, 0, static_cast<uint8_t>(i)), (i == 5) ? 10 : 100 + i, 0);
        }

        cache.Insert("new.tnic", SERVER, 100, 0);

        CHECK_TRUE(cache.Lookup("new.tnic", 0, address));
        CHECK_FALSE(cache.Lookup("hosta5.tnic", 0, address));
        CHECK_TRUE(cache.Lookup("hosta4.tnic", 0, address));
        CHECK_TRUE(cache.Lookup("hostb5.tnic", 0, address));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(NetworkStackAddressingTests)
    {
        NetworkStack stack;
        FakeInterface nic;
        uint8_t frame[ETHERNET_MAX_FRAME];
        SentDatagram sent;

        void Feed(size_t length, uint64_t now)
        {
            stack.Input(nic, frame, length, now);
        }

        //  The next frame sent, as a UDP datagram.

        bool NextDatagram()
        {
            size_t length = 0;
            const uint8_t *taken = nic.Take(length);

            return (taken != nullptr) && ParseSentUdp(taken, length, sent);
        }

        //  A DHCP lease of HOST from SERVER, whose MAC the stack then learns from an ARP request.

        void Lease(uint64_t now, uint32_t seconds = 3600)
        {
            DhcpMessage message;

            nic.taken = nic.count;
            CHECK_TRUE(stack.StartDhcp(nic, now));
            CHECK_TRUE(NextDatagram());
            CHECK_TRUE(ParseDhcpMessage(sent.udp.payload, sent.udp.payload_length, message));
            Feed(DhcpFrame(frame, Reply(DhcpMessageType::OFFER, message.xid), IPv4Address::Broadcast()), now);
            CHECK_TRUE(NextDatagram());
            Feed(DhcpFrame(frame, Reply(DhcpMessageType::ACK, message.xid, HOST, seconds), IPv4Address::Broadcast()), now);

            memset(frame, 0, ETHERNET_MIN_FRAME);
            WriteEthernetHeader(frame, ETHERNET_BROADCAST, SERVER_MAC, ETHERTYPE_ARP);
            WriteArpPacket(frame + ETHERNET_HEADER_SIZE, ArpPacket{ARP_REQUEST, SERVER_MAC, SERVER, MACAddress(), HOST});
            Feed(ETHERNET_MIN_FRAME, now);
            nic.taken = nic.count;
        }

        void Configure()
        {
            NetworkStack::Configuration configuration;

            configuration.address = HOST;
            configuration.prefix_length = 24;
            configuration.gateway = SERVER;
            configuration.dns_server = SERVER;

            CHECK_TRUE(stack.Bind(nic, configuration));

            memset(frame, 0, ETHERNET_MIN_FRAME);
            WriteEthernetHeader(frame, ETHERNET_BROADCAST, SERVER_MAC, ETHERTYPE_ARP);
            WriteArpPacket(frame + ETHERNET_HEADER_SIZE, ArpPacket{ARP_REQUEST, SERVER_MAC, SERVER, MACAddress(), HOST});
            Feed(ETHERNET_MIN_FRAME, 0);
            nic.taken = nic.count;
        }
    };
#pragma GCC diagnostic pop

    TEST(NetworkStackAddressingTests, DhcpBroadcastsFromNoAddressThenConfiguresTheLease)
    {
        DhcpMessage message;
        NetworkStack::Configuration configuration;

        CHECK_TRUE(stack.StartDhcp(nic, 0));
        CHECK_TRUE(stack.Configured(nic, configuration));
        CHECK_TRUE(configuration.address.IsUnspecified());

        CHECK_TRUE(NextDatagram());
        CHECK_TRUE(sent.destination_mac == ETHERNET_BROADCAST);
        CHECK_TRUE(sent.source.IsUnspecified());
        CHECK_TRUE(sent.destination.IsBroadcast());
        CHECK_EQUAL(DHCP_CLIENT_PORT, sent.udp.source_port);
        CHECK_EQUAL(DHCP_SERVER_PORT, sent.udp.destination_port);
        CHECK_TRUE(ParseDhcpMessage(sent.udp.payload, sent.udp.payload_length, message));
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::DISCOVER), static_cast<int>(message.type));

        Feed(DhcpFrame(frame, Reply(DhcpMessageType::OFFER, message.xid), IPv4Address::Broadcast()), 10);
        CHECK_TRUE(NextDatagram());

        const uint32_t completions = stack.Completions();

        Feed(DhcpFrame(frame, Reply(DhcpMessageType::ACK, message.xid), IPv4Address::Broadcast()), 20);

        CHECK_TRUE(stack.Configured(nic, configuration));
        CHECK_TRUE(configuration.address == HOST);
        CHECK_EQUAL(24, configuration.prefix_length);
        CHECK_TRUE(configuration.gateway == SERVER);
        CHECK_TRUE(configuration.dns_server == SERVER);
        CHECK_EQUAL(completions + 1, stack.Completions());
        CHECK_EQUAL(1, stack.Count(Counter::DHCP_LEASES));

        NetworkStack::DhcpStatus status;

        CHECK_TRUE(stack.Dhcp(nic, status));
        CHECK_EQUAL(static_cast<int>(State::BOUND), static_cast<int>(status.state));
        CHECK_EQUAL(20 + 1800000, stack.NextDeadline());
    }

    TEST(NetworkStackAddressingTests, WithoutAnAddressOnlyBroadcastsAreTaken)
    {
        CHECK_TRUE(stack.StartDhcp(nic, 0));
        nic.taken = nic.count;

        const uint8_t payload[4] = {1, 2, 3, 4};

        Feed(UdpFrame(frame, HOST_MAC, SERVER, HOST, 7, 5000, payload, sizeof(payload)), 0);
        CHECK_EQUAL(1, stack.Count(Counter::IP_NOT_FOR_US));

        memset(frame, 0, ETHERNET_MIN_FRAME);
        WriteEthernetHeader(frame, ETHERNET_BROADCAST, SERVER_MAC, ETHERTYPE_ARP);
        WriteArpPacket(frame + ETHERNET_HEADER_SIZE, ArpPacket{ARP_REQUEST, SERVER_MAC, SERVER, MACAddress(), IPv4Address()});
        Feed(ETHERNET_MIN_FRAME, 0);
        CHECK_EQUAL(0, nic.Pending());
        CHECK_EQUAL(0, stack.Count(Counter::ARP_REPLIES_SENT));

        const int32_t echo = stack.StartEcho(SERVER, 1, 8, 0);

        CHECK_TRUE(echo >= 0);
        CHECK_EQUAL(static_cast<int>(NetworkStack::EchoState::NO_ROUTE), static_cast<int>(stack.Echo(echo).state));
        CHECK_EQUAL(1, stack.Count(Counter::IP_NO_ROUTE));

        //  A reply to a client that isn't asking is no one's.

        Feed(DhcpFrame(frame, Reply(DhcpMessageType::ACK, 1), IPv4Address::Broadcast()), 0);
        CHECK_EQUAL(0, stack.Count(Counter::DHCP_LEASES));
    }

    TEST(NetworkStackAddressingTests, LostLeaseUnconfiguresAndUnbindReleases)
    {
        Lease(0, 100);

        stack.Poll(50000);
        CHECK_TRUE(NextDatagram());
        CHECK_TRUE(sent.destination == SERVER);
        CHECK_TRUE(sent.destination_mac == SERVER_MAC);
        CHECK_TRUE(sent.source == HOST);

        DhcpMessage request;

        CHECK_TRUE(ParseDhcpMessage(sent.udp.payload, sent.udp.payload_length, request));
        Feed(DhcpFrame(frame, Reply(DhcpMessageType::NAK, request.xid), IPv4Address::Broadcast()), 50010);

        NetworkStack::Configuration configuration;

        CHECK_TRUE(stack.Configured(nic, configuration));
        CHECK_TRUE(configuration.address.IsUnspecified());
        CHECK_EQUAL(1, stack.Count(Counter::DHCP_LEASES_LOST));
        for (uint32_t i = 0; i < ArpCache::ENTRIES; i++)
        {
            CHECK_EQUAL(static_cast<int>(ArpCache::State::FREE), static_cast<int>(stack.Neighbours(nic)->At(i).state));
        }

        Lease(60000);
        CHECK_TRUE(stack.Unbind(nic));
        CHECK_TRUE(NextDatagram());

        DhcpMessage release;

        CHECK_TRUE(ParseDhcpMessage(sent.udp.payload, sent.udp.payload_length, release));
        CHECK_EQUAL(static_cast<int>(DhcpMessageType::RELEASE), static_cast<int>(release.type));
        CHECK_TRUE(sent.destination == SERVER);
        CHECK_FALSE(stack.Configured(nic, configuration));
    }

    TEST(NetworkStackAddressingTests, StaticConfigurationStopsDhcp)
    {
        CHECK_TRUE(stack.StartDhcp(nic, 0));
        Configure();

        NetworkStack::DhcpStatus status;

        CHECK_TRUE(stack.Dhcp(nic, status));
        CHECK_EQUAL(static_cast<int>(State::STOPPED), static_cast<int>(status.state));
        CHECK_EQUAL(ArpCache::LIFETIME_MS, stack.NextDeadline());       //  the server's ARP entry, and no DHCP timer

        NetworkStack::Configuration bad;

        bad.address = HOST;
        bad.prefix_length = 24;
        bad.dns_server = IPv4Address::Broadcast();
        CHECK_FALSE(stack.Bind(nic, bad));
    }

    TEST(NetworkStackAddressingTests, LookupQueriesTheServerThenAnswersFromTheCache)
    {
        Configure();

        const int32_t slot = stack.StartLookup("Peer.TNIC", 0);

        CHECK_TRUE(slot >= 0);
        CHECK_EQUAL(static_cast<int>(LookupState::WAITING), static_cast<int>(stack.Lookup(slot).state));
        CHECK_TRUE(NextDatagram());
        CHECK_TRUE(sent.destination == SERVER);
        CHECK_EQUAL(DNS_SERVER_PORT, sent.udp.destination_port);
        CHECK_TRUE(sent.udp.source_port >= NetworkStack::FIRST_EPHEMERAL_PORT);

        const uint16_t id = LoadBE16(sent.udp.payload);
        const uint16_t port = sent.udp.source_port;
        uint8_t response[512];
        const size_t length = DnsResponse(response, id, "peer.tnic", true, OTHER, 60);

        Feed(UdpFrame(frame, HOST_MAC, SERVER, HOST, DNS_SERVER_PORT, port, response, length), 100);

        CHECK_EQUAL(static_cast<int>(LookupState::RESOLVED), static_cast<int>(stack.Lookup(slot).state));
        CHECK_TRUE(stack.Lookup(slot).address == OTHER);
        CHECK_FALSE(stack.Lookup(slot).cached);
        stack.FinishLookup(slot);

        const int32_t again = stack.StartLookup("peer.tnic.", 200);

        CHECK_EQUAL(static_cast<int>(LookupState::RESOLVED), static_cast<int>(stack.Lookup(again).state));
        CHECK_TRUE(stack.Lookup(again).cached);
        CHECK_EQUAL(0, nic.Pending());
        CHECK_EQUAL(1, stack.Count(Counter::DNS_CACHE_HITS));
        stack.FinishLookup(again);

        CHECK_TRUE(stack.Lookup(stack.StartLookup("peer.tnic", 60100)).state == LookupState::WAITING);
    }

    TEST(NetworkStackAddressingTests, LookupRetriesThenTimesOut)
    {
        Configure();

        const int32_t slot = stack.StartLookup("lost.tnic", 0);

        CHECK_EQUAL(NetworkStack::DNS_RETRY_MS, stack.NextDeadline());

        for (uint32_t query = 2; query <= NetworkStack::DNS_ATTEMPTS; query++)
        {
            stack.Poll(NetworkStack::DNS_RETRY_MS * (query - 1));
            CHECK_EQUAL(query, stack.Lookup(slot).queries);
        }

        stack.Poll(NetworkStack::DNS_RETRY_MS * NetworkStack::DNS_ATTEMPTS);
        CHECK_EQUAL(static_cast<int>(LookupState::TIMED_OUT), static_cast<int>(stack.Lookup(slot).state));
        CHECK_EQUAL(NetworkStack::DNS_ATTEMPTS, nic.Pending());
        CHECK_EQUAL(NetworkStack::DNS_ATTEMPTS, stack.Count(Counter::DNS_QUERIES_SENT));
    }

    TEST(NetworkStackAddressingTests, ForgedResponsesLeaveTheLookupWaiting)
    {
        Configure();

        const int32_t slot = stack.StartLookup("peer.tnic", 0);

        CHECK_TRUE(NextDatagram());

        const uint16_t id = LoadBE16(sent.udp.payload);
        const uint16_t port = sent.udp.source_port;
        uint8_t response[512];

        size_t length = DnsResponse(response, static_cast<uint16_t>(id + 1), "peer.tnic", true, OTHER, 60);
        Feed(UdpFrame(frame, HOST_MAC, SERVER, HOST, DNS_SERVER_PORT, port, response, length), 1);

        length = DnsResponse(response, id, "peer.tnic", true, OTHER, 60);
        Feed(UdpFrame(frame, HOST_MAC, OTHER, HOST, DNS_SERVER_PORT, port, response, length), 1);
        Feed(UdpFrame(frame, HOST_MAC, SERVER, HOST, 5353, port, response, length), 1);
        Feed(UdpFrame(frame, HOST_MAC, SERVER, HOST, DNS_SERVER_PORT, port, response, 5), 1);

        CHECK_EQUAL(static_cast<int>(LookupState::WAITING), static_cast<int>(stack.Lookup(slot).state));
        CHECK_EQUAL(4, stack.Count(Counter::DNS_RESPONSES_IGNORED));
    }

    TEST(NetworkStackAddressingTests, LookupsWithoutAServerOrWithABadNameEndAtOnce)
    {
        CHECK_EQUAL(static_cast<int>(LookupState::NO_SERVER), static_cast<int>(stack.Lookup(stack.StartLookup("peer.tnic", 0)).state));
        CHECK_EQUAL(static_cast<int>(LookupState::BAD_NAME), static_cast<int>(stack.Lookup(stack.StartLookup("a..b", 0)).state));

        for (int32_t slot = 0; slot < static_cast<int32_t>(NetworkStack::MAX_LOOKUPS); slot++)
        {
            stack.FinishLookup(slot);
        }

        for (uint32_t i = 0; i < NetworkStack::MAX_LOOKUPS; i++)
        {
            CHECK_TRUE(stack.StartLookup("x.tnic", 0) >= 0);
        }

        CHECK_EQUAL(-1, stack.StartLookup("x.tnic", 0));
    }

    TEST(NetworkStackAddressingTests, SocketsQueueTheirDatagramsAndDropTheRest)
    {
        Configure();

        const int32_t socket = stack.OpenUdp(5000);

        CHECK_TRUE(socket >= 0);
        CHECK_EQUAL(-1, stack.OpenUdp(5000));
        CHECK_EQUAL(-1, stack.OpenUdp(DHCP_CLIENT_PORT));

        for (uint8_t i = 0; i < NetworkStack::UDP_QUEUE_DEPTH + 1; i++)
        {
            const uint8_t payload[3] = {i, i, i};

            Feed(UdpFrame(frame, HOST_MAC, SERVER, HOST, static_cast<uint16_t>(100 + i), 5000, payload, sizeof(payload)), 0);
        }

        CHECK_EQUAL(1, stack.Count(Counter::UDP_QUEUE_DROPS));

        uint8_t data[8];
        size_t length = 0;
        IPv4Address source;
        uint16_t port = 0;

        for (uint8_t i = 0; i < NetworkStack::UDP_QUEUE_DEPTH; i++)
        {
            CHECK_TRUE(stack.ReceiveUdp(socket, data, sizeof(data), length, source, port));
            CHECK_EQUAL(3, length);
            CHECK_EQUAL(i, data[0]);
            CHECK_EQUAL(100 + i, port);
            CHECK_TRUE(source == SERVER);
        }

        CHECK_FALSE(stack.ReceiveUdp(socket, data, sizeof(data), length, source, port));

        Feed(UdpFrame(frame, HOST_MAC, SERVER, HOST, 1, 5001, data, 1), 0);
        CHECK_EQUAL(1, stack.Count(Counter::UDP_NO_PORT));

        stack.CloseUdp(socket);
        CHECK_TRUE(stack.OpenUdp(5000) >= 0);
    }

    TEST(NetworkStackAddressingTests, EphemeralPortsAreDistinctAndInRange)
    {
        int32_t sockets[NetworkStack::MAX_UDP_SOCKETS];

        for (uint32_t i = 0; i < NetworkStack::MAX_UDP_SOCKETS; i++)
        {
            sockets[i] = stack.OpenUdp(0);
            CHECK_TRUE(sockets[i] >= 0);
            CHECK_TRUE(stack.UdpPort(sockets[i]) >= NetworkStack::FIRST_EPHEMERAL_PORT);

            for (uint32_t j = 0; j < i; j++)
            {
                CHECK_TRUE(stack.UdpPort(sockets[i]) != stack.UdpPort(sockets[j]));
            }
        }

        CHECK_EQUAL(-1, stack.OpenUdp(0));
    }

    TEST(NetworkStackAddressingTests, SentDatagramsCarryAValidChecksum)
    {
        Configure();

        const int32_t socket = stack.OpenUdp(0);
        const uint8_t payload[5] = {9, 8, 7, 6, 5};

        CHECK_TRUE(stack.SendUdp(socket, SERVER, 7, payload, sizeof(payload), 0));
        CHECK_TRUE(NextDatagram());
        CHECK_TRUE(sent.source == HOST);
        CHECK_EQUAL(stack.UdpPort(socket), sent.udp.source_port);
        CHECK_EQUAL(7, sent.udp.destination_port);
        CHECK_EQUAL(sizeof(payload), sent.udp.payload_length);
        CHECK_EQUAL(0, memcmp(payload, sent.udp.payload, sizeof(payload)));

        CHECK_FALSE(stack.SendUdp(socket, SERVER, 0, payload, sizeof(payload), 0));
        CHECK_FALSE(stack.SendUdp(socket, SERVER, 7, payload, NetworkStack::MAX_UDP_PAYLOAD + 1, 0));
        CHECK_FALSE(stack.SendUdp(NetworkStack::MAX_UDP_SOCKETS, SERVER, 7, payload, 1, 0));
    }

    TEST(NetworkStackAddressingTests, MutatedDhcpAndDnsFramesAreSurvived)
    {
        Configure();

        const int32_t slot = stack.StartLookup("peer.tnic", 0);

        CHECK_TRUE(NextDatagram());

        const uint16_t id = LoadBE16(sent.udp.payload);
        const uint16_t port = sent.udp.source_port;
        uint8_t response[512];
        uint8_t original[ETHERNET_MAX_FRAME];
        const size_t dns_length = DnsResponse(response, static_cast<uint16_t>(id + 1), "peer.tnic", true, OTHER, 60);
        const size_t dns_frame = UdpFrame(original, HOST_MAC, SERVER, HOST, DNS_SERVER_PORT, port, response, dns_length);

        for (uint32_t round = 0; round < 10000; round++)
        {
            memcpy(frame, original, dns_frame);
            frame[ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + UDP_HEADER_SIZE + NextRandom() % dns_length] = static_cast<uint8_t>(NextRandom());
            StoreBE16(frame + ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + 6, 0);
            Feed(ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + UDP_HEADER_SIZE + 1 + NextRandom() % dns_length, 0);
        }

        CHECK_TRUE(stack.Lookup(slot).state != LookupState::FREE);

        stack.Unbind(nic);
        CHECK_TRUE(stack.StartDhcp(nic, 0));

        DhcpMessage discover;

        nic.taken = nic.count - 1;
        CHECK_TRUE(NextDatagram());
        CHECK_TRUE(ParseDhcpMessage(sent.udp.payload, sent.udp.payload_length, discover));

        const size_t dhcp_frame = DhcpFrame(original, Reply(DhcpMessageType::OFFER, discover.xid), IPv4Address::Broadcast());

        for (uint32_t round = 0; round < 10000; round++)
        {
            memcpy(frame, original, dhcp_frame);
            frame[ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + UDP_HEADER_SIZE + DHCP_MIN_MESSAGE + NextRandom() % 60] = static_cast<uint8_t>(NextRandom());
            StoreBE16(frame + ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + 6, 0);
            Feed(dhcp_frame, 0);
            nic.taken = nic.count = 0;
        }
    }
} // namespace
