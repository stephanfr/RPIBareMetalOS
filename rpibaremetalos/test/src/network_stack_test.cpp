// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "net/arp.h"
#include "net/ethernet.h"
#include "net/icmp.h"
#include "net/ipv4.h"
#include "net/network_stack.h"

#include <string.h>

namespace
{
    using Counter = NetworkStack::Counter;
    using EchoState = NetworkStack::EchoState;

    const IPv4Address HOST(10, 0, 2, 15);
    const IPv4Address PEER(10, 0, 2, 2);
    const IPv4Address SILENT(10, 0, 2, 99);
    const IPv4Address REMOTE(198, 51, 100, 7);
    const MACAddress HOST_MAC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x01);
    const MACAddress PEER_MAC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x02);

    //  Records what the stack transmits.

    class FakeInterface : public NetworkInterface
    {
    public:
        static constexpr uint32_t CAPACITY = 16;

        explicit FakeInterface(const MACAddress &address)
            : address_(address)
        {
        }

        const char *Name() const override
        {
            return "fake0";
        }

        MACAddress Address() const override
        {
            return address_;
        }

        uint32_t MTU() const override
        {
            return 1500;
        }

        bool LinkUp() const override
        {
            return link_up;
        }

        TransmitResult Transmit(const uint8_t *frame, size_t length) override
        {
            if (!link_up)
            {
                return TransmitResult::LINK_DOWN;
            }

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

        //  The oldest frame not yet taken, or null.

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

        bool link_up = true;
        uint8_t frames[CAPACITY][ETHERNET_MAX_FRAME];
        size_t lengths[CAPACITY];
        uint32_t count = 0;
        uint32_t taken = 0;

    private:
        MACAddress address_;
    };

    //  Builds what the peer at 10.0.2.2 would send.

    size_t ArpFrame(uint8_t *frame, uint16_t operation, const MACAddress &sender_mac, IPv4Address sender, const MACAddress &target_mac,
                    IPv4Address target, const MACAddress &destination)
    {
        memset(frame, 0, ETHERNET_MIN_FRAME);
        WriteEthernetHeader(frame, destination, sender_mac, ETHERTYPE_ARP);
        WriteArpPacket(frame + ETHERNET_HEADER_SIZE, ArpPacket{operation, sender_mac, sender, target_mac, target});

        return ETHERNET_MIN_FRAME;
    }

    size_t IcmpFrame(uint8_t *frame, IPv4Address source, IPv4Address destination, uint8_t type, uint16_t identifier, uint16_t sequence,
                     size_t payload_length)
    {
        uint8_t *icmp = frame + ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE;

        for (size_t i = 0; i < payload_length; i++)
        {
            icmp[ICMP_HEADER_SIZE + i] = static_cast<uint8_t>(i);
        }

        const size_t icmp_length = WriteIcmpEcho(icmp, type, identifier, sequence, icmp + ICMP_HEADER_SIZE, payload_length);

        WriteEthernetHeader(frame, HOST_MAC, PEER_MAC, ETHERTYPE_IPV4);
        WriteIPv4Header(frame + ETHERNET_HEADER_SIZE, IP_PROTOCOL_ICMP, source, destination, icmp_length, 77, 64);

        return ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + icmp_length;
    }

    //  An ICMP error from 'source' quoting the datagram in 'original' (a whole frame).

    size_t IcmpErrorFrame(uint8_t *frame, IPv4Address source, uint8_t type, uint8_t code, const uint8_t *original)
    {
        uint8_t *icmp = frame + ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE;
        const size_t quoted = IPV4_HEADER_SIZE + ICMP_HEADER_SIZE;

        memset(icmp, 0, ICMP_HEADER_SIZE);
        icmp[0] = type;
        icmp[1] = code;
        memcpy(icmp + ICMP_HEADER_SIZE, original + ETHERNET_HEADER_SIZE, quoted);
        StoreBE16(icmp + 2, InternetChecksum(icmp, ICMP_HEADER_SIZE + quoted));

        WriteEthernetHeader(frame, HOST_MAC, PEER_MAC, ETHERTYPE_IPV4);
        WriteIPv4Header(frame + ETHERNET_HEADER_SIZE, IP_PROTOCOL_ICMP, source, HOST, ICMP_HEADER_SIZE + quoted, 78, 64);

        return ETHERNET_HEADER_SIZE + IPV4_HEADER_SIZE + ICMP_HEADER_SIZE + quoted;
    }

    bool IsArpRequestFor(const uint8_t *frame, size_t length, IPv4Address target)
    {
        EthernetHeader header;
        ArpPacket packet;

        return ParseEthernetHeader(frame, length, header) && (header.destination == ETHERNET_BROADCAST) && (header.source == HOST_MAC) &&
               (header.ethertype == ETHERTYPE_ARP) && ParseArpPacket(frame + ETHERNET_HEADER_SIZE, length - ETHERNET_HEADER_SIZE, packet) &&
               (packet.operation == ARP_REQUEST) && (packet.sender_hardware == HOST_MAC) && (packet.sender_address == HOST) &&
               (packet.target_address == target);
    }

    //  The ICMP message in a frame the stack sent to 'destination_mac', or false.

    bool SentIcmp(const uint8_t *frame, size_t length, const MACAddress &destination_mac, IPv4Address destination, IcmpMessage &message)
    {
        EthernetHeader ethernet;
        IPv4Header ip;

        return ParseEthernetHeader(frame, length, ethernet) && (ethernet.destination == destination_mac) && (ethernet.source == HOST_MAC) &&
               (ethernet.ethertype == ETHERTYPE_IPV4) &&
               (ParseIPv4Header(frame + ETHERNET_HEADER_SIZE, length - ETHERNET_HEADER_SIZE, ip) == IPv4ParseResult::SUCCESS) &&
               (ip.protocol == IP_PROTOCOL_ICMP) && (ip.source == HOST) && (ip.destination == destination) && (ip.ttl == IPV4_DEFAULT_TTL) &&
               ParseIcmpMessage(frame + ETHERNET_HEADER_SIZE + ip.header_length, ip.total_length - ip.header_length, message);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(NetworkStackConfigurationTests)
    {
        NetworkStack stack;
        FakeInterface nic{HOST_MAC};
    };

    TEST_GROUP(NetworkStackTests)
    {
        NetworkStack stack;
        FakeInterface nic{HOST_MAC};
        uint8_t frame[ETHERNET_MAX_FRAME];
        uint64_t now = 1000;

        void setup() override
        {
            NetworkStack::Configuration configuration;

            configuration.address = HOST;
            configuration.prefix_length = 24;
            configuration.gateway = PEER;

            CHECK_TRUE(stack.Bind(nic, configuration));
        }

        //  Answers the stack's ARP request for 'address' as 'mac'.

        void AnswerArp(IPv4Address address, const MACAddress &mac)
        {
            size_t length = 0;
            const uint8_t *sent = nic.Take(length);

            CHECK_TRUE(sent != nullptr);
            CHECK_TRUE(IsArpRequestFor(sent, length, address));
            stack.Input(nic, frame, ArpFrame(frame, ARP_REPLY, mac, address, HOST_MAC, HOST, HOST_MAC), now);
        }

        //  The peer's MAC, learned as the peer asking for ours.

        void LearnPeer()
        {
            size_t length = 0;

            stack.Input(nic, frame, ArpFrame(frame, ARP_REQUEST, PEER_MAC, PEER, MACAddress(), HOST, ETHERNET_BROADCAST), now);
            CHECK_TRUE(nic.Take(length) != nullptr);
        }

        uint64_t Count(Counter counter)
        {
            return stack.Count(counter);
        }
    };

    TEST_GROUP(NetworkStackHostileInputTests)
    {
        NetworkStack stack;
        FakeInterface nic{HOST_MAC};
        uint8_t frame[ETHERNET_MAX_FRAME];

        void setup() override
        {
            NetworkStack::Configuration configuration;

            configuration.address = HOST;
            configuration.prefix_length = 24;
            CHECK_TRUE(stack.Bind(nic, configuration));
        }
    };
#pragma GCC diagnostic pop

    TEST(NetworkStackConfigurationTests, RejectsAddressesThatCannotBeAHost)
    {
        NetworkStack::Configuration configuration;

        configuration.prefix_length = 24;

        const IPv4Address bad[] = {IPv4Address(), IPv4Address::Broadcast(), IPv4Address(224, 0, 0, 1), IPv4Address(10, 0, 2, 255)};

        for (const IPv4Address &address : bad)
        {
            configuration.address = address;
            CHECK_FALSE(stack.Bind(nic, configuration));
        }

        configuration.address = HOST;

        const uint32_t bad_prefixes[] = {0, 31, 32};

        for (uint32_t prefix : bad_prefixes)
        {
            configuration.prefix_length = prefix;
            CHECK_FALSE(stack.Bind(nic, configuration));
        }

        configuration.prefix_length = 24;
        configuration.gateway = IPv4Address(10, 0, 3, 1);
        CHECK_FALSE(stack.Bind(nic, configuration));

        configuration.gateway = PEER;
        CHECK_TRUE(stack.Bind(nic, configuration));
    }

    TEST(NetworkStackConfigurationTests, BindsUpToTheTableAndUnbinds)
    {
        FakeInterface others[NetworkStack::MAX_BINDINGS] = {FakeInterface(HOST_MAC), FakeInterface(HOST_MAC), FakeInterface(HOST_MAC),
                                                            FakeInterface(HOST_MAC)};
        NetworkStack::Configuration configuration;
        NetworkStack::Configuration read;

        configuration.prefix_length = 24;

        for (uint32_t i = 0; i < NetworkStack::MAX_BINDINGS; i++)
        {
            configuration.address = IPv4Address(10, 0, static_cast<uint8_t>(i), 15);
            CHECK_TRUE(stack.Bind(others[i], configuration));
        }

        configuration.address = HOST;
        CHECK_FALSE(stack.Bind(nic, configuration));
        CHECK_FALSE(stack.Configured(nic, read));
        CHECK_FALSE(stack.Unbind(nic));

        CHECK_TRUE(stack.Unbind(others[2]));
        CHECK_TRUE(stack.Bind(nic, configuration));
        CHECK_TRUE(stack.Configured(nic, read));
        CHECK_EQUAL(HOST.Value(), read.address.Value());
        POINTERS_EQUAL(&nic, stack.BoundInterface(2));

        configuration.address = IPv4Address(10, 0, 2, 16);
        CHECK_TRUE(stack.Bind(nic, configuration));
        CHECK_TRUE(stack.Configured(nic, read));
        CHECK_EQUAL(IPv4Address(10, 0, 2, 16).Value(), read.address.Value());
    }

    TEST(NetworkStackConfigurationTests, IgnoresFramesFromUnboundInterfaces)
    {
        uint8_t frame[ETHERNET_MIN_FRAME];

        stack.Input(nic, frame, ArpFrame(frame, ARP_REQUEST, PEER_MAC, PEER, MACAddress(), HOST, ETHERNET_BROADCAST), 0);

        CHECK_EQUAL(0U, nic.count);
        CHECK_EQUAL(0U, stack.Count(Counter::FRAMES_RECEIVED));
    }

    TEST(NetworkStackTests, EchoResolvesTheNextHopThenCompletes)
    {
        size_t length = 0;
        IcmpMessage message;

        const int32_t slot = stack.StartEcho(PEER, 1, 56, now);

        CHECK(slot >= 0);
        CHECK_EQUAL(static_cast<int>(EchoState::WAITING), static_cast<int>(stack.Echo(slot).state));
        CHECK_EQUAL(1U, nic.Pending());
        CHECK_EQUAL(1U, Count(Counter::ARP_REQUESTS_SENT));
        CHECK_EQUAL(ETHERNET_MIN_FRAME, nic.lengths[0]);

        AnswerArp(PEER, PEER_MAC);

        const uint8_t *sent = nic.Take(length);

        CHECK_TRUE(sent != nullptr);
        CHECK_TRUE(SentIcmp(sent, length, PEER_MAC, PEER, message));
        CHECK_EQUAL(ICMP_ECHO_REQUEST, message.type);
        CHECK_EQUAL(NetworkStack::ECHO_IDENTIFIER_BASE + slot, message.identifier);
        CHECK_EQUAL(1, message.sequence);
        CHECK_EQUAL(56U, message.data_length);

        const uint32_t completions = stack.Completions();

        now += 3;
        stack.Input(nic, frame, IcmpFrame(frame, PEER, HOST, ICMP_ECHO_REPLY, message.identifier, 1, 56), now);

        const NetworkStack::EchoStatus status = stack.Echo(slot);

        CHECK_EQUAL(static_cast<int>(EchoState::REPLIED), static_cast<int>(status.state));
        CHECK_EQUAL(PEER.Value(), status.responder.Value());
        CHECK_EQUAL(3U, status.answered_ms - status.sent_ms);
        CHECK_EQUAL(completions + 1, stack.Completions());
        CHECK_EQUAL(1U, Count(Counter::ICMP_ECHO_REPLIES));
        CHECK_EQUAL(1U, Count(Counter::IP_SENT));

        stack.FinishEcho(slot);
        CHECK_EQUAL(static_cast<int>(EchoState::FREE), static_cast<int>(stack.Echo(slot).state));
    }

    TEST(NetworkStackTests, ResolvedNeighboursAreNotAskedAgain)
    {
        size_t length = 0;
        IcmpMessage message;

        LearnPeer();

        const int32_t slot = stack.StartEcho(PEER, 2, 0, now);
        const uint8_t *sent = nic.Take(length);

        CHECK_TRUE(SentIcmp(sent, length, PEER_MAC, PEER, message));
        CHECK_EQUAL(0U, Count(Counter::ARP_REQUESTS_SENT));
        CHECK_EQUAL(static_cast<int>(EchoState::WAITING), static_cast<int>(stack.Echo(slot).state));
    }

    TEST(NetworkStackTests, RepliesOnlyMatchTheirEcho)
    {
        size_t length = 0;
        IcmpMessage message;

        LearnPeer();

        const int32_t slot = stack.StartEcho(PEER, 5, 8, now);

        const uint8_t *sent = nic.Take(length);
        CHECK_TRUE(SentIcmp(sent, length, PEER_MAC, PEER, message));

        stack.Input(nic, frame, IcmpFrame(frame, PEER, HOST, ICMP_ECHO_REPLY, message.identifier, 6, 8), now);
        stack.Input(nic, frame, IcmpFrame(frame, PEER, HOST, ICMP_ECHO_REPLY, message.identifier + 1, 5, 8), now);
        stack.Input(nic, frame, IcmpFrame(frame, PEER, HOST, ICMP_ECHO_REPLY, message.identifier, 5, 9), now);
        stack.Input(nic, frame, IcmpFrame(frame, IPv4Address(10, 0, 2, 3), HOST, ICMP_ECHO_REPLY, message.identifier, 5, 8), now);

        CHECK_EQUAL(static_cast<int>(EchoState::WAITING), static_cast<int>(stack.Echo(slot).state));
        CHECK_EQUAL(0U, Count(Counter::ICMP_ECHO_REPLIES));
    }

    TEST(NetworkStackTests, AnswersArpRequestsForItsAddressOnly)
    {
        size_t length = 0;
        EthernetHeader header;
        ArpPacket packet;
        MACAddress hardware;

        stack.Input(nic, frame, ArpFrame(frame, ARP_REQUEST, PEER_MAC, PEER, MACAddress(), IPv4Address(10, 0, 2, 77), ETHERNET_BROADCAST), now);

        CHECK_EQUAL(0U, nic.Pending());

        stack.Input(nic, frame, ArpFrame(frame, ARP_REQUEST, PEER_MAC, PEER, MACAddress(), HOST, ETHERNET_BROADCAST), now);

        const uint8_t *sent = nic.Take(length);

        CHECK_TRUE(sent != nullptr);
        CHECK_TRUE(ParseEthernetHeader(sent, length, header));
        CHECK_TRUE(header.destination == PEER_MAC);
        CHECK_TRUE(ParseArpPacket(sent + ETHERNET_HEADER_SIZE, length - ETHERNET_HEADER_SIZE, packet));
        CHECK_EQUAL(ARP_REPLY, packet.operation);
        CHECK_TRUE(packet.sender_hardware == HOST_MAC);
        CHECK_EQUAL(HOST.Value(), packet.sender_address.Value());
        CHECK_TRUE(packet.target_hardware == PEER_MAC);
        CHECK_EQUAL(PEER.Value(), packet.target_address.Value());
        CHECK_EQUAL(1U, Count(Counter::ARP_REPLIES_SENT));

        //  Asked for us, so the asker was learned.

        CHECK_TRUE(const_cast<ArpCache *>(stack.Neighbours(nic))->Lookup(PEER, now, hardware));
        CHECK_TRUE(hardware == PEER_MAC);
    }

    TEST(NetworkStackTests, ArpFromOthersDoesNotFillTheCache)
    {
        MACAddress hardware;

        stack.Input(nic, frame, ArpFrame(frame, ARP_REQUEST, PEER_MAC, PEER, MACAddress(), IPv4Address(10, 0, 2, 77), ETHERNET_BROADCAST), now);
        stack.Input(nic, frame, ArpFrame(frame, ARP_REPLY, PEER_MAC, PEER, HOST_MAC, IPv4Address(10, 0, 2, 77), HOST_MAC), now);

        CHECK_FALSE(const_cast<ArpCache *>(stack.Neighbours(nic))->Lookup(PEER, now, hardware));
    }

    TEST(NetworkStackTests, ProbesAndClaimsOnOurAddressTeachNothing)
    {
        MACAddress hardware;
        size_t length = 0;

        stack.Input(nic, frame, ArpFrame(frame, ARP_REQUEST, PEER_MAC, IPv4Address(), MACAddress(), HOST, ETHERNET_BROADCAST), now);
        CHECK_TRUE(nic.Take(length) != nullptr); //  a probe for our address is answered

        stack.Input(nic, frame, ArpFrame(frame, ARP_REPLY, PEER_MAC, HOST, HOST_MAC, HOST, HOST_MAC), now);

        CHECK_FALSE(const_cast<ArpCache *>(stack.Neighbours(nic))->Lookup(HOST, now, hardware));
        CHECK_FALSE(const_cast<ArpCache *>(stack.Neighbours(nic))->Lookup(IPv4Address(), now, hardware));
    }

    TEST(NetworkStackTests, AnswersEchoRequestsToItsAddress)
    {
        size_t length = 0;
        IcmpMessage message;

        LearnPeer();

        stack.Input(nic, frame, IcmpFrame(frame, PEER, HOST, ICMP_ECHO_REQUEST, 0x1234, 9, 1000), now);

        const uint8_t *sent = nic.Take(length);

        CHECK_TRUE(sent != nullptr);
        CHECK_TRUE(SentIcmp(sent, length, PEER_MAC, PEER, message));
        CHECK_EQUAL(ICMP_ECHO_REPLY, message.type);
        CHECK_EQUAL(0x1234, message.identifier);
        CHECK_EQUAL(9, message.sequence);
        CHECK_EQUAL(1000U, message.data_length);

        for (size_t i = 0; i < message.data_length; i++)
        {
            CHECK_EQUAL(static_cast<uint8_t>(i), message.data[i]);
        }

        CHECK_EQUAL(1U, Count(Counter::ICMP_ECHOES_ANSWERED));
    }

    TEST(NetworkStackTests, IgnoresEchoRequestsToBroadcasts)
    {
        LearnPeer();

        stack.Input(nic, frame, IcmpFrame(frame, PEER, IPv4Address(10, 0, 2, 255), ICMP_ECHO_REQUEST, 1, 1, 8), now);
        stack.Input(nic, frame, IcmpFrame(frame, PEER, IPv4Address::Broadcast(), ICMP_ECHO_REQUEST, 1, 2, 8), now);

        CHECK_EQUAL(0U, nic.Pending());
        CHECK_EQUAL(2U, Count(Counter::ICMP_RECEIVED));
        CHECK_EQUAL(0U, Count(Counter::ICMP_ECHOES_ANSWERED));
    }

    TEST(NetworkStackTests, OffLinkDestinationsGoThroughTheGateway)
    {
        size_t length = 0;
        IcmpMessage message;

        stack.StartEcho(REMOTE, 1, 0, now);

        AnswerArp(PEER, PEER_MAC);

        const uint8_t *sent = nic.Take(length);
        CHECK_TRUE(SentIcmp(sent, length, PEER_MAC, REMOTE, message));
    }

    TEST(NetworkStackTests, NoGatewayMeansNoRoute)
    {
        NetworkStack::Configuration configuration;

        configuration.address = HOST;
        configuration.prefix_length = 24;
        stack.Bind(nic, configuration);

        const int32_t slot = stack.StartEcho(REMOTE, 1, 0, now);

        CHECK_EQUAL(static_cast<int>(EchoState::NO_ROUTE), static_cast<int>(stack.Echo(slot).state));
        CHECK_EQUAL(0U, nic.Pending());
        CHECK_EQUAL(1U, Count(Counter::IP_NO_ROUTE));
    }

    TEST(NetworkStackTests, UnansweredArpRetriesThenFailsTheEcho)
    {
        const int32_t slot = stack.StartEcho(SILENT, 1, 0, now);
        const uint32_t completions = stack.Completions();

        CHECK_EQUAL(now + ArpCache::RETRY_MS, stack.NextDeadline());

        for (uint64_t t = now; t <= now + 5 * ArpCache::RETRY_MS; t += 100)
        {
            stack.Poll(t);
        }

        CHECK_EQUAL(ArpCache::MAX_REQUESTS, nic.Pending());

        size_t length = 0;

        while (nic.Pending() > 0)
        {
            const uint8_t *request = nic.Take(length);

            CHECK_TRUE(IsArpRequestFor(request, length, SILENT));
        }

        CHECK_EQUAL(static_cast<int>(EchoState::UNRESOLVED), static_cast<int>(stack.Echo(slot).state));
        CHECK_EQUAL(completions + 1, stack.Completions());
        CHECK_EQUAL(1U, Count(Counter::ARP_FAILURES));
        CHECK_EQUAL(1U, Count(Counter::HELD_FRAMES_DROPPED));
        CHECK_EQUAL(NetworkStack::NO_DEADLINE, stack.NextDeadline());
    }

    TEST(NetworkStackTests, ErrorsQuotingAnEchoCompleteIt)
    {
        size_t length = 0;

        LearnPeer();

        const int32_t slot = stack.StartEcho(REMOTE, 3, 0, now);
        const uint8_t *sent = nic.Take(length);

        stack.Input(nic, frame, IcmpErrorFrame(frame, PEER, ICMP_DESTINATION_UNREACHABLE, 1, sent), now + 1);

        const NetworkStack::EchoStatus status = stack.Echo(slot);

        CHECK_EQUAL(static_cast<int>(EchoState::UNREACHABLE), static_cast<int>(status.state));
        CHECK_EQUAL(ICMP_DESTINATION_UNREACHABLE, status.error_type);
        CHECK_EQUAL(1, status.error_code);
        CHECK_EQUAL(PEER.Value(), status.responder.Value());
        CHECK_EQUAL(1U, Count(Counter::ICMP_ERRORS_RECEIVED));
    }

    TEST(NetworkStackTests, HoldsOnlyAsManyFramesAsItHasRoomFor)
    {
        int32_t slots[NetworkStack::MAX_HELD_FRAMES + 1];

        for (uint32_t i = 0; i <= NetworkStack::MAX_HELD_FRAMES; i++)
        {
            slots[i] = stack.StartEcho(IPv4Address(10, 0, 2, static_cast<uint8_t>(100 + i)), 1, 0, now);
        }

        for (uint32_t i = 0; i < NetworkStack::MAX_HELD_FRAMES; i++)
        {
            CHECK_EQUAL(static_cast<int>(EchoState::WAITING), static_cast<int>(stack.Echo(slots[i]).state));
        }

        CHECK_EQUAL(static_cast<int>(EchoState::NOT_SENT), static_cast<int>(stack.Echo(slots[NetworkStack::MAX_HELD_FRAMES]).state));
        CHECK_EQUAL(1U, Count(Counter::HELD_FRAMES_DROPPED));
    }

    TEST(NetworkStackTests, EchoSlotsRunOut)
    {
        LearnPeer();

        for (uint32_t i = 0; i < NetworkStack::MAX_ECHOES; i++)
        {
            CHECK_EQUAL(static_cast<int32_t>(i), stack.StartEcho(PEER, static_cast<uint16_t>(i), 0, now));
        }

        CHECK_EQUAL(-1, stack.StartEcho(PEER, 99, 0, now));

        stack.FinishEcho(3);
        CHECK_EQUAL(3, stack.StartEcho(PEER, 99, 0, now));
        CHECK_EQUAL(-1, stack.StartEcho(PEER, 100, NetworkStack::MAX_ECHO_PAYLOAD + 1, now));
    }

    TEST(NetworkStackTests, LinkDownFailsTheEcho)
    {
        LearnPeer();
        nic.link_up = false;

        const int32_t slot = stack.StartEcho(PEER, 1, 0, now);

        CHECK_EQUAL(static_cast<int>(EchoState::NOT_SENT), static_cast<int>(stack.Echo(slot).state));
        CHECK_EQUAL(1U, Count(Counter::TRANSMIT_FAILURES));
        CHECK_EQUAL(0U, Count(Counter::IP_SENT));
    }

    TEST(NetworkStackTests, UnbindingDropsHeldFrames)
    {
        const int32_t slot = stack.StartEcho(SILENT, 1, 0, now);

        CHECK_TRUE(stack.Unbind(nic));
        CHECK_EQUAL(static_cast<int>(EchoState::NOT_SENT), static_cast<int>(stack.Echo(slot).state));
        CHECK_EQUAL(NetworkStack::NO_DEADLINE, stack.NextDeadline());
        CHECK_TRUE(stack.Neighbours(nic) == nullptr);
    }

    TEST(NetworkStackHostileInputTests, EachMalformationIsCountedAndIgnored)
    {
        IPv4Header ip;

        auto frame_for_us = [&]()
        { return IcmpFrame(frame, PEER, HOST, ICMP_ECHO_REQUEST, 1, 1, 8); };

        size_t length = frame_for_us();
        frame[0] ^= 0x02; //  another station's MAC
        stack.Input(nic, frame, length, 0);
        CHECK_EQUAL(1U, stack.Count(Counter::FRAMES_NOT_FOR_US));

        length = frame_for_us();
        frame[12] = 0x86; //  IPv6
        frame[13] = 0xDD;
        stack.Input(nic, frame, length, 0);
        CHECK_EQUAL(1U, stack.Count(Counter::UNKNOWN_ETHERTYPES));

        length = frame_for_us();
        frame[ETHERNET_HEADER_SIZE + 10] ^= 0x01; //  IP checksum
        stack.Input(nic, frame, length, 0);
        stack.Input(nic, frame, ETHERNET_HEADER_SIZE + 10, 0); //  truncated
        CHECK_EQUAL(2U, stack.Count(Counter::IP_MALFORMED));

        length = IcmpFrame(frame, PEER, IPv4Address(10, 0, 2, 16), ICMP_ECHO_REQUEST, 1, 1, 8);
        stack.Input(nic, frame, length, 0);
        CHECK_EQUAL(1U, stack.Count(Counter::IP_NOT_FOR_US));

        length = frame_for_us();
        CHECK_EQUAL(static_cast<int>(IPv4ParseResult::SUCCESS),
                    static_cast<int>(ParseIPv4Header(frame + ETHERNET_HEADER_SIZE, length - ETHERNET_HEADER_SIZE, ip)));
        StoreBE16(frame + ETHERNET_HEADER_SIZE + 6, 0x2000); //  more fragments
        StoreBE16(frame + ETHERNET_HEADER_SIZE + 10, 0);
        StoreBE16(frame + ETHERNET_HEADER_SIZE + 10, InternetChecksum(frame + ETHERNET_HEADER_SIZE, IPV4_HEADER_SIZE));
        stack.Input(nic, frame, length, 0);
        CHECK_EQUAL(1U, stack.Count(Counter::IP_FRAGMENTS_DROPPED));

        length = frame_for_us();
        frame[ETHERNET_HEADER_SIZE + 9] = 6; //  TCP
        StoreBE16(frame + ETHERNET_HEADER_SIZE + 10, 0);
        StoreBE16(frame + ETHERNET_HEADER_SIZE + 10, InternetChecksum(frame + ETHERNET_HEADER_SIZE, IPV4_HEADER_SIZE));
        stack.Input(nic, frame, length, 0);
        CHECK_EQUAL(1U, stack.Count(Counter::IP_UNKNOWN_PROTOCOLS));

        length = frame_for_us();
        frame[length - 1] ^= 0xFF; //  ICMP checksum
        stack.Input(nic, frame, length, 0);
        CHECK_EQUAL(1U, stack.Count(Counter::ICMP_MALFORMED));

        length = ArpFrame(frame, ARP_REQUEST, PEER_MAC, PEER, MACAddress(), HOST, ETHERNET_BROADCAST);
        frame[ETHERNET_HEADER_SIZE + 4] = 8;
        stack.Input(nic, frame, length, 0);
        CHECK_EQUAL(1U, stack.Count(Counter::ARP_MALFORMED));

        CHECK_EQUAL(0U, nic.count);
        CHECK_EQUAL(0U, stack.Count(Counter::ICMP_ECHOES_ANSWERED));
    }

    //  Random bit flips, truncations and extensions of each kind of frame the stack parses.  The stack must not
    //      read past the frame or crash, and anything it sends stays a well-formed frame.

    TEST(NetworkStackHostileInputTests, SurvivesMutatedFrames)
    {
        uint8_t originals[4][ETHERNET_MAX_FRAME];
        size_t lengths[4];
        uint8_t mutated[ETHERNET_MAX_FRAME];
        uint64_t state = 0x9E3779B97F4A7C15ULL;

        auto next = [&]()
        {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return state;
        };

        lengths[0] = ArpFrame(originals[0], ARP_REQUEST, PEER_MAC, PEER, MACAddress(), HOST, ETHERNET_BROADCAST);
        lengths[1] = IcmpFrame(originals[1], PEER, HOST, ICMP_ECHO_REQUEST, 1, 1, 64);
        lengths[2] = IcmpFrame(originals[2], PEER, HOST, ICMP_ECHO_REPLY, NetworkStack::ECHO_IDENTIFIER_BASE, 1, 0);
        lengths[3] = IcmpErrorFrame(originals[3], PEER, ICMP_DESTINATION_UNREACHABLE, 3, originals[1]);

        for (uint32_t round = 0; round < 20000; round++)
        {
            const uint32_t kind = static_cast<uint32_t>(next() % 4);
            size_t length = lengths[kind];

            memcpy(mutated, originals[kind], length);

            const uint32_t flips = 1 + static_cast<uint32_t>(next() % 4);

            for (uint32_t i = 0; i < flips; i++)
            {
                mutated[ETHERNET_HEADER_SIZE + next() % (length - ETHERNET_HEADER_SIZE)] ^= static_cast<uint8_t>(1U << (next() % 8));
            }

            switch (next() % 4)
            {
            case 0:
                length = ETHERNET_HEADER_SIZE + next() % (length - ETHERNET_HEADER_SIZE + 1);
                break;
            case 1:
                length += next() % (ETHERNET_MAX_FRAME - length + 1);
                break;
            default:
                break;
            }

            if ((round % 64) == 0)
            {
                stack.StartEcho(PEER, static_cast<uint16_t>(round), next() % 128, round);
            }

            stack.Input(nic, mutated, length, round);
            stack.Poll(round);

            size_t sent_length;
            const uint8_t *sent;

            while ((sent = nic.Take(sent_length)) != nullptr)
            {
                CHECK(sent_length >= ETHERNET_MIN_FRAME);
                CHECK(sent_length <= ETHERNET_MAX_FRAME);
            }

            nic.count = 0;
            nic.taken = 0;

            for (int32_t slot = 0; slot < static_cast<int32_t>(NetworkStack::MAX_ECHOES); slot++)
            {
                if (stack.Echo(slot).state != EchoState::WAITING)
                {
                    stack.FinishEcho(slot);
                }
            }
        }

        CHECK(stack.Count(Counter::FRAMES_RECEIVED) == 20000);
    }
} // namespace
