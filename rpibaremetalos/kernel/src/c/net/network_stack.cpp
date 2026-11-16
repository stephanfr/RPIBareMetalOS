// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/network_stack.h"

#include <string.h>

#include "net/icmp.h"
#include "net/ipv4.h"
#include "net/udp.h"

namespace
{
    constexpr size_t IP_OFFSET = ETHERNET_HEADER_SIZE;
    constexpr size_t PAYLOAD_OFFSET = IP_OFFSET + IPV4_HEADER_SIZE;
    constexpr size_t ECHO_DATA_OFFSET = PAYLOAD_OFFSET + ICMP_HEADER_SIZE;
    constexpr size_t UDP_DATA_OFFSET = PAYLOAD_OFFSET + UDP_HEADER_SIZE;

    constexpr uint32_t MIN_PREFIX = 1;
    constexpr uint32_t MAX_PREFIX = 30;
    constexpr uint32_t EPHEMERAL_PORTS = 65536 - NetworkStack::FIRST_EPHEMERAL_PORT;

    bool IsUnicast(IPv4Address address)
    {
        return !address.IsUnspecified() && !address.IsBroadcast() && !address.IsMulticast();
    }
} // namespace

static_assert(NetworkStack::MAX_ECHO_PAYLOAD + ECHO_DATA_OFFSET == ETHERNET_MAX_FRAME);
static_assert(NetworkStack::MAX_UDP_PAYLOAD + UDP_DATA_OFFSET == ETHERNET_MAX_FRAME);
static_assert(DHCP_MAX_MESSAGE <= NetworkStack::MAX_UDP_PAYLOAD);
static_assert(DNS_MAX_QUERY <= NetworkStack::MAX_UDP_PAYLOAD);

NetworkStack::NetworkStack()
{
}

void NetworkStack::Seed(uint64_t seed)
{
    random_ = (seed != 0) ? seed : 0x9E3779B97F4A7C15ULL;
}

uint64_t NetworkStack::Random()
{
    //  xorshift64*

    random_ ^= random_ >> 12;
    random_ ^= random_ << 25;
    random_ ^= random_ >> 27;

    return random_ * 2685821657736338717ULL;
}

NetworkStack::Binding *NetworkStack::Find(const NetworkInterface &interface)
{
    for (Binding &binding : bindings_)
    {
        if (binding.interface == &interface)
        {
            return &binding;
        }
    }

    return nullptr;
}

const NetworkStack::Binding *NetworkStack::Find(const NetworkInterface &interface) const
{
    return const_cast<NetworkStack *>(this)->Find(interface);
}

//  The interface's binding, or a free one for it, emptied of what it held; null when the table is full.

NetworkStack::Binding *NetworkStack::Claim(NetworkInterface &interface)
{
    Binding *binding = Find(interface);

    for (uint32_t i = 0; (binding == nullptr) && (i < MAX_BINDINGS); i++)
    {
        binding = (bindings_[i].interface == nullptr) ? &bindings_[i] : nullptr;
    }

    if (binding == nullptr)
    {
        return nullptr;
    }

    DropAllHeld(static_cast<uint32_t>(binding - bindings_));

    binding->interface = &interface;
    binding->configuration = Configuration();
    binding->neighbours.Clear();
    binding->dhcp.Stop();

    return binding;
}

bool NetworkStack::Bind(NetworkInterface &interface, const Configuration &configuration)
{
    if (!IsUnicast(configuration.address) || (configuration.prefix_length < MIN_PREFIX) || (configuration.prefix_length > MAX_PREFIX) ||
        (configuration.address == configuration.address.SubnetBroadcast(configuration.prefix_length)) ||
        (!configuration.gateway.IsUnspecified() &&
         (!IsUnicast(configuration.gateway) || !configuration.gateway.InSubnet(configuration.address, configuration.prefix_length))) ||
        (!configuration.dns_server.IsUnspecified() && !IsUnicast(configuration.dns_server)))
    {
        return false;
    }

    Binding *binding = Claim(interface);

    if (binding == nullptr)
    {
        return false;
    }

    binding->configuration = configuration;

    return true;
}

bool NetworkStack::StartDhcp(NetworkInterface &interface, uint64_t now_ms)
{
    Binding *binding = Claim(interface);

    if (binding == nullptr)
    {
        return false;
    }

    BindingDhcpSender sender(*this, static_cast<uint32_t>(binding - bindings_), now_ms);

    binding->dhcp.Start(interface.Address(), Random(), now_ms, sender);

    return true;
}

bool NetworkStack::Unbind(NetworkInterface &interface)
{
    Binding *binding = Find(interface);

    if (binding == nullptr)
    {
        return false;
    }

    const uint32_t index = static_cast<uint32_t>(binding - bindings_);

    //  The RELEASE goes out while the binding still has its address.  It carries no time.

    BindingDhcpSender sender(*this, index, 0);

    binding->dhcp.Release(sender);

    DropAllHeld(index);

    binding->interface = nullptr;
    binding->configuration = Configuration();
    binding->neighbours.Clear();

    return true;
}

bool NetworkStack::Configured(const NetworkInterface &interface, Configuration &configuration) const
{
    const Binding *binding = Find(interface);

    if (binding == nullptr)
    {
        return false;
    }

    configuration = binding->configuration;

    return true;
}

bool NetworkStack::Dhcp(const NetworkInterface &interface, DhcpStatus &status) const
{
    const Binding *binding = Find(interface);

    if (binding == nullptr)
    {
        return false;
    }

    status.state = binding->dhcp.GetState();
    status.lease = binding->dhcp.CurrentLease();
    status.statistics = binding->dhcp.Counts();

    return true;
}

NetworkInterface *NetworkStack::BoundInterface(uint32_t index) const
{
    return (index < MAX_BINDINGS) ? bindings_[index].interface : nullptr;
}

const ArpCache *NetworkStack::Neighbours(const NetworkInterface &interface) const
{
    const Binding *binding = Find(interface);

    return (binding != nullptr) ? &binding->neighbours : nullptr;
}

//  Without an address yet, only the limited broadcast reaches us: DHCP's servers broadcast to a client that asks.

bool NetworkStack::IsOurs(const Binding &binding, IPv4Address destination) const
{
    const Configuration &configuration = binding.configuration;

    if (configuration.address.IsUnspecified())
    {
        return destination.IsBroadcast();
    }

    return (destination == configuration.address) || destination.IsBroadcast() ||
           (destination == configuration.address.SubnetBroadcast(configuration.prefix_length));
}

//  On-link first, then the first gateway.  The limited broadcast leaves by the first interface with an address.

bool NetworkStack::Route(IPv4Address destination, uint32_t &binding, IPv4Address &next_hop) const
{
    for (uint32_t i = 0; i < MAX_BINDINGS; i++)
    {
        const Binding &candidate = bindings_[i];

        if ((candidate.interface != nullptr) && !candidate.configuration.address.IsUnspecified() &&
            (destination.IsBroadcast() || destination.InSubnet(candidate.configuration.address, candidate.configuration.prefix_length)))
        {
            binding = i;
            next_hop = destination;
            return true;
        }
    }

    for (uint32_t i = 0; i < MAX_BINDINGS; i++)
    {
        const Binding &candidate = bindings_[i];

        if ((candidate.interface != nullptr) && !candidate.configuration.address.IsUnspecified() &&
            !candidate.configuration.gateway.IsUnspecified())
        {
            binding = i;
            next_hop = candidate.configuration.gateway;
            return true;
        }
    }

    return false;
}

void NetworkStack::Input(NetworkInterface &interface, const uint8_t *frame, size_t length, uint64_t now_ms)
{
    Binding *binding = Find(interface);
    EthernetHeader header;

    if (binding == nullptr)
    {
        return;
    }

    Increment(Counter::FRAMES_RECEIVED);

    if (!ParseEthernetHeader(frame, length, header) ||
        ((header.destination != interface.Address()) && (header.destination != ETHERNET_BROADCAST)))
    {
        Increment(Counter::FRAMES_NOT_FOR_US);
        return;
    }

    const uint32_t index = static_cast<uint32_t>(binding - bindings_);

    switch (header.ethertype)
    {
    case ETHERTYPE_ARP:
        InputArp(index, frame + ETHERNET_HEADER_SIZE, length - ETHERNET_HEADER_SIZE, now_ms);
        break;

    case ETHERTYPE_IPV4:
        InputIPv4(index, frame + ETHERNET_HEADER_SIZE, length - ETHERNET_HEADER_SIZE, now_ms);
        break;

    default:
        Increment(Counter::UNKNOWN_ETHERTYPES);
        break;
    }
}

void NetworkStack::InputArp(uint32_t index, const uint8_t *data, size_t length, uint64_t now_ms)
{
    Binding &binding = bindings_[index];
    ArpPacket packet;

    Increment(Counter::ARP_RECEIVED);

    if (!ParseArpPacket(data, length, packet))
    {
        Increment(Counter::ARP_MALFORMED);
        return;
    }

    const IPv4Address ours = binding.configuration.address;

    //  With no address there is nothing to answer, and nobody to resolve.

    if (ours.IsUnspecified())
    {
        return;
    }

    const bool for_us = (packet.target_address == ours);

    //  A probe (sender 0.0.0.0) and a claim on our own address teach nothing.

    if (IsUnicast(packet.sender_address) && (packet.sender_address != ours) && !IsGroupAddress(packet.sender_hardware))
    {
        if (binding.neighbours.Update(packet.sender_address, packet.sender_hardware, now_ms, for_us))
        {
            Release(index, packet.sender_address, packet.sender_hardware);
        }
    }

    if (for_us && (packet.operation == ARP_REQUEST) && !IsGroupAddress(packet.sender_hardware))
    {
        SendArp(index, ARP_REPLY, packet.sender_hardware, packet.sender_address);
    }
}

void NetworkStack::InputIPv4(uint32_t index, const uint8_t *data, size_t length, uint64_t now_ms)
{
    IPv4Header header;

    Increment(Counter::IP_RECEIVED);

    if ((ParseIPv4Header(data, length, header) != IPv4ParseResult::SUCCESS) || !IsUnicast(header.source))
    {
        Increment(Counter::IP_MALFORMED);
        return;
    }

    if (!IsOurs(bindings_[index], header.destination))
    {
        Increment(Counter::IP_NOT_FOR_US);
        return;
    }

    if (header.IsFragment())
    {
        Increment(Counter::IP_FRAGMENTS_DROPPED);
        return;
    }

    const uint8_t *payload = data + header.header_length;
    const size_t payload_length = header.total_length - header.header_length;

    switch (header.protocol)
    {
    case IP_PROTOCOL_ICMP:
        InputIcmp(index, header.source, header.destination, payload, payload_length, now_ms);
        break;

    case IP_PROTOCOL_UDP:
        InputUdp(index, header.source, header.destination, payload, payload_length, now_ms);
        break;

    default:
        Increment(Counter::IP_UNKNOWN_PROTOCOLS);
        break;
    }
}

void NetworkStack::InputIcmp(uint32_t index, const IPv4Address &source, const IPv4Address &destination, const uint8_t *data,
                             size_t length, uint64_t now_ms)
{
    IcmpMessage message;

    Increment(Counter::ICMP_RECEIVED);

    if (!ParseIcmpMessage(data, length, message))
    {
        Increment(Counter::ICMP_MALFORMED);
        return;
    }

    switch (message.type)
    {
    case ICMP_ECHO_REQUEST:
    {
        //  Not to a broadcast: a whole subnet answering one ping is an amplifier.

        if ((destination != bindings_[index].configuration.address) || (message.data_length > MAX_ECHO_PAYLOAD))
        {
            break;
        }

        memcpy(frame_ + ECHO_DATA_OFFSET, message.data, message.data_length);

        const size_t icmp_length = WriteIcmpEcho(frame_ + PAYLOAD_OFFSET, ICMP_ECHO_REPLY, message.identifier, message.sequence,
                                                 frame_ + ECHO_DATA_OFFSET, message.data_length);

        Increment(Counter::ICMP_ECHOES_ANSWERED);
        SendIPv4(IP_PROTOCOL_ICMP, source, icmp_length, now_ms, -1);
        break;
    }

    case ICMP_ECHO_REPLY:
    {
        const uint32_t slot = static_cast<uint16_t>(message.identifier - ECHO_IDENTIFIER_BASE);

        if (slot >= MAX_ECHOES)
        {
            break;
        }

        EchoSlot &echo = echoes_[slot];

        if ((echo.status.state == EchoState::WAITING) && (echo.sequence == message.sequence) && (echo.status.destination == source) &&
            (echo.payload_length == message.data_length))
        {
            echo.status.responder = source;
            echo.status.answered_ms = now_ms;
            Increment(Counter::ICMP_ECHO_REPLIES);
            CompleteEcho(static_cast<int32_t>(slot), EchoState::REPLIED);
        }
        break;
    }

    case ICMP_DESTINATION_UNREACHABLE:
    case ICMP_TIME_EXCEEDED:
    {
        IcmpQuote quote;

        Increment(Counter::ICMP_ERRORS_RECEIVED);

        if (!ParseIcmpQuote(message.data, message.data_length, quote) || !quote.echo_request ||
            (quote.source != bindings_[index].configuration.address))
        {
            break;
        }

        const uint32_t slot = static_cast<uint16_t>(quote.identifier - ECHO_IDENTIFIER_BASE);

        if ((slot < MAX_ECHOES) && (echoes_[slot].status.state == EchoState::WAITING) && (echoes_[slot].sequence == quote.sequence) &&
            (echoes_[slot].status.destination == quote.destination))
        {
            EchoStatus &status = echoes_[slot].status;

            status.responder = source;
            status.error_type = message.type;
            status.error_code = message.code;
            status.answered_ms = now_ms;
            CompleteEcho(static_cast<int32_t>(slot), EchoState::UNREACHABLE);
        }
        break;
    }

    default:
        break;
    }
}

//  DHCP replies go to the binding's client; DNS responses to the lookup whose port they reach, from its server; the
//      rest to an open socket.

void NetworkStack::InputUdp(uint32_t index, const IPv4Address &source, const IPv4Address &destination, const uint8_t *data,
                            size_t length, uint64_t now_ms)
{
    UdpDatagram datagram;

    Increment(Counter::UDP_RECEIVED);

    if (!ParseUdpDatagram(data, length, source, destination, datagram))
    {
        Increment(Counter::UDP_MALFORMED);
        return;
    }

    if (datagram.destination_port == DHCP_CLIENT_PORT)
    {
        if ((datagram.source_port == DHCP_SERVER_PORT) && (bindings_[index].dhcp.GetState() != DhcpClient::State::STOPPED))
        {
            InputDhcp(index, datagram.payload, datagram.payload_length, now_ms);
        }
        else
        {
            Increment(Counter::UDP_NO_PORT);
        }

        return;
    }

    for (uint32_t i = 0; i < MAX_LOOKUPS; i++)
    {
        const LookupSlot &lookup = lookups_[i];

        if ((lookup.status.state == LookupState::WAITING) && (lookup.port == datagram.destination_port))
        {
            if ((source == lookup.server) && (datagram.source_port == DNS_SERVER_PORT))
            {
                InputDns(i, datagram.payload, datagram.payload_length, now_ms);
            }
            else
            {
                Increment(Counter::DNS_RESPONSES_IGNORED);
            }

            return;
        }
    }

    for (UdpSocket &socket : sockets_)
    {
        if (!socket.open || (socket.port != datagram.destination_port))
        {
            continue;
        }

        if (socket.count >= UDP_QUEUE_DEPTH)
        {
            Increment(Counter::UDP_QUEUE_DROPS);
            return;
        }

        QueuedDatagram &queued = socket.queue[(socket.head + socket.count) % UDP_QUEUE_DEPTH];

        queued.source = source;
        queued.port = datagram.source_port;
        queued.length = datagram.payload_length;
        memcpy(queued.data, datagram.payload, datagram.payload_length);
        socket.count++;
        Complete();
        return;
    }

    Increment(Counter::UDP_NO_PORT);
}

void NetworkStack::InputDhcp(uint32_t index, const uint8_t *data, size_t length, uint64_t now_ms)
{
    DhcpMessage message;

    if (!ParseDhcpMessage(data, length, message))
    {
        Increment(Counter::DHCP_MALFORMED);
        return;
    }

    BindingDhcpSender sender(*this, index, now_ms);

    ApplyDhcp(index, bindings_[index].dhcp.Input(message, now_ms, sender));
}

void NetworkStack::ApplyDhcp(uint32_t index, DhcpClient::Event event)
{
    Binding &binding = bindings_[index];
    const DhcpClient::Lease &lease = binding.dhcp.CurrentLease();

    switch (event)
    {
    case DhcpClient::Event::LEASED:
    case DhcpClient::Event::RENEWED:
    {
        const bool moved = !(binding.configuration.address == lease.address);

        if (moved)
        {
            DropAllHeld(index);
            binding.neighbours.Clear();
        }

        binding.configuration.address = lease.address;
        binding.configuration.prefix_length = lease.prefix_length;
        binding.configuration.gateway = lease.gateway;
        binding.configuration.dns_server = lease.dns_server;

        Increment((event == DhcpClient::Event::LEASED) ? Counter::DHCP_LEASES : Counter::DHCP_RENEWALS);
        Complete();
        break;
    }

    case DhcpClient::Event::LOST:
        DropAllHeld(index);
        binding.neighbours.Clear();
        binding.configuration = Configuration();
        Increment(Counter::DHCP_LEASES_LOST);
        Complete();
        break;

    case DhcpClient::Event::NONE:
        break;
    }
}

void NetworkStack::BindingDhcpSender::SendDhcp(const uint8_t *message, size_t length, IPv4Address source, IPv4Address destination)
{
    uint8_t *frame = stack_.frame_;

    memcpy(frame + UDP_DATA_OFFSET, message, length);

    const size_t udp_length = WriteUdpHeader(frame + PAYLOAD_OFFSET, source, destination, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, length);

    stack_.Increment(Counter::UDP_SENT);

    if (destination.IsBroadcast())
    {
        stack_.SendIPv4Via(binding_, destination, IP_PROTOCOL_UDP, source, destination, udp_length, now_ms_, -1);
    }
    else
    {
        stack_.SendIPv4(IP_PROTOCOL_UDP, destination, udp_length, now_ms_, -1);
    }
}

void NetworkStack::SendIPv4(uint8_t protocol, IPv4Address destination, size_t payload_length, uint64_t now_ms, int32_t echo)
{
    uint32_t index;
    IPv4Address next_hop;

    if (!Route(destination, index, next_hop))
    {
        Increment(Counter::IP_NO_ROUTE);
        CompleteEcho(echo, EchoState::NO_ROUTE);
        return;
    }

    SendIPv4Via(index, next_hop, protocol, bindings_[index].configuration.address, destination, payload_length, now_ms, echo);
}

void NetworkStack::SendIPv4Via(uint32_t index, IPv4Address next_hop, uint8_t protocol, IPv4Address source, IPv4Address destination,
                               size_t payload_length, uint64_t now_ms, int32_t echo)
{
    Binding &binding = bindings_[index];
    const Configuration &configuration = binding.configuration;
    const size_t length = PAYLOAD_OFFSET + payload_length;
    MACAddress hardware;

    WriteIPv4Header(frame_ + IP_OFFSET, protocol, source, destination, payload_length, next_identification_++, IPV4_DEFAULT_TTL);
    StoreBE16(frame_ + 2 * MACAddress::MAC_ADDRESS_LENGTH, ETHERTYPE_IPV4);

    if (next_hop.IsBroadcast() ||
        (!configuration.address.IsUnspecified() && (next_hop == configuration.address.SubnetBroadcast(configuration.prefix_length))))
    {
        SendFrame(index, ETHERNET_BROADCAST, frame_, length, echo);
    }
    else if (binding.neighbours.Lookup(next_hop, now_ms, hardware))
    {
        SendFrame(index, hardware, frame_, length, echo);
    }
    else
    {
        Hold(index, next_hop, frame_, length, now_ms, echo);

        if (binding.neighbours.Resolve(next_hop, now_ms))
        {
            SendArp(index, ARP_REQUEST, MACAddress(), next_hop);
        }
    }
}

bool NetworkStack::SendUdpFrame(uint16_t source_port, IPv4Address destination, uint16_t destination_port, size_t payload_length,
                                uint64_t now_ms)
{
    uint32_t index;
    IPv4Address next_hop;

    if (!Route(destination, index, next_hop))
    {
        Increment(Counter::IP_NO_ROUTE);
        return false;
    }

    const IPv4Address source = bindings_[index].configuration.address;
    const size_t udp_length = WriteUdpHeader(frame_ + PAYLOAD_OFFSET, source, destination, source_port, destination_port, payload_length);

    Increment(Counter::UDP_SENT);
    SendIPv4Via(index, next_hop, IP_PROTOCOL_UDP, source, destination, udp_length, now_ms, -1);

    return true;
}

//  'frame' has room for ETHERNET_MAX_FRAME bytes and its ethertype in place.

void NetworkStack::SendFrame(uint32_t index, const MACAddress &destination, uint8_t *frame, size_t length, int32_t echo)
{
    NetworkInterface &interface = *bindings_[index].interface;

    memcpy(frame, destination.Bytes(), MACAddress::MAC_ADDRESS_LENGTH);
    memcpy(frame + MACAddress::MAC_ADDRESS_LENGTH, interface.Address().Bytes(), MACAddress::MAC_ADDRESS_LENGTH);

    if (length < ETHERNET_MIN_FRAME)
    {
        memset(frame + length, 0, ETHERNET_MIN_FRAME - length);
        length = ETHERNET_MIN_FRAME;
    }

    if (interface.Transmit(frame, length) != NetworkInterface::TransmitResult::SENT)
    {
        Increment(Counter::TRANSMIT_FAILURES);
        CompleteEcho(echo, EchoState::NOT_SENT);
        return;
    }

    if (LoadBE16(frame + 2 * MACAddress::MAC_ADDRESS_LENGTH) == ETHERTYPE_IPV4)
    {
        Increment(Counter::IP_SENT);
    }
}

void NetworkStack::SendArp(uint32_t index, uint16_t operation, const MACAddress &target_hardware, IPv4Address target)
{
    Binding &binding = bindings_[index];
    const ArpPacket packet = {operation, binding.interface->Address(), binding.configuration.address, target_hardware, target};

    StoreBE16(frame_ + 2 * MACAddress::MAC_ADDRESS_LENGTH, ETHERTYPE_ARP);
    WriteArpPacket(frame_ + ETHERNET_HEADER_SIZE, packet);

    Increment((operation == ARP_REQUEST) ? Counter::ARP_REQUESTS_SENT : Counter::ARP_REPLIES_SENT);
    SendFrame(index, (operation == ARP_REQUEST) ? ETHERNET_BROADCAST : target_hardware, frame_, ETHERNET_HEADER_SIZE + ARP_PACKET_SIZE, -1);
}

void NetworkStack::Hold(uint32_t index, IPv4Address next_hop, const uint8_t *frame, size_t length, uint64_t now_ms, int32_t echo)
{
    for (HeldFrame &held : held_)
    {
        if (!held.used)
        {
            held.used = true;
            held.binding = index;
            held.next_hop = next_hop;
            held.expires_ms = now_ms + HOLD_MS;
            held.echo = echo;
            held.length = length;
            memcpy(held.frame, frame, length);
            return;
        }
    }

    Increment(Counter::HELD_FRAMES_DROPPED);
    CompleteEcho(echo, EchoState::NOT_SENT);
}

void NetworkStack::Release(uint32_t index, IPv4Address next_hop, const MACAddress &hardware)
{
    for (HeldFrame &held : held_)
    {
        if (held.used && (held.binding == index) && (held.next_hop == next_hop))
        {
            held.used = false;
            SendFrame(index, hardware, held.frame, held.length, held.echo);
        }
    }
}

void NetworkStack::DropHeld(uint32_t index, IPv4Address next_hop, EchoState echo_state)
{
    for (HeldFrame &held : held_)
    {
        if (held.used && (held.binding == index) && (held.next_hop == next_hop))
        {
            held.used = false;
            Increment(Counter::HELD_FRAMES_DROPPED);
            CompleteEcho(held.echo, echo_state);
        }
    }
}

void NetworkStack::DropAllHeld(uint32_t index)
{
    for (HeldFrame &held : held_)
    {
        if (held.used && (held.binding == index))
        {
            held.used = false;
            Increment(Counter::HELD_FRAMES_DROPPED);
            CompleteEcho(held.echo, EchoState::NOT_SENT);
        }
    }
}

void NetworkStack::Poll(uint64_t now_ms)
{
    for (uint32_t index = 0; index < MAX_BINDINGS; index++)
    {
        Binding &binding = bindings_[index];

        if (binding.interface == nullptr)
        {
            continue;
        }

        binding.neighbours.Poll(
            now_ms,
            [&](IPv4Address address)
            { SendArp(index, ARP_REQUEST, MACAddress(), address); },
            [&](IPv4Address address)
            {
                Increment(Counter::ARP_FAILURES);
                DropHeld(index, address, EchoState::UNRESOLVED);
            });

        BindingDhcpSender sender(*this, index, now_ms);

        ApplyDhcp(index, binding.dhcp.Poll(now_ms, sender));
    }

    //  A frame whose resolution was evicted from a full cache, rather than failed, ends here.

    for (HeldFrame &held : held_)
    {
        if (held.used && (now_ms >= held.expires_ms))
        {
            DropHeld(held.binding, held.next_hop, EchoState::UNRESOLVED);
        }
    }

    for (uint32_t i = 0; i < MAX_LOOKUPS; i++)
    {
        LookupSlot &lookup = lookups_[i];

        if ((lookup.status.state != LookupState::WAITING) || (now_ms < lookup.deadline_ms))
        {
            continue;
        }

        if (lookup.status.queries >= DNS_ATTEMPTS)
        {
            CompleteLookup(i, LookupState::TIMED_OUT);
        }
        else
        {
            SendQuery(i, now_ms);
        }
    }
}

uint64_t NetworkStack::NextDeadline() const
{
    uint64_t next = NO_DEADLINE;

    for (const Binding &binding : bindings_)
    {
        if (binding.interface != nullptr)
        {
            const uint64_t arp = binding.neighbours.NextDeadline();
            const uint64_t dhcp = binding.dhcp.NextDeadline();

            next = (arp < next) ? arp : next;
            next = (dhcp < next) ? dhcp : next;
        }
    }

    for (const HeldFrame &held : held_)
    {
        if (held.used && (held.expires_ms < next))
        {
            next = held.expires_ms;
        }
    }

    for (const LookupSlot &lookup : lookups_)
    {
        if ((lookup.status.state == LookupState::WAITING) && (lookup.deadline_ms < next))
        {
            next = lookup.deadline_ms;
        }
    }

    return next;
}

int32_t NetworkStack::StartEcho(IPv4Address destination, uint16_t sequence, size_t payload_length, uint64_t now_ms)
{
    if (payload_length > MAX_ECHO_PAYLOAD)
    {
        return -1;
    }

    for (uint32_t slot = 0; slot < MAX_ECHOES; slot++)
    {
        EchoSlot &echo = echoes_[slot];

        if (echo.status.state != EchoState::FREE)
        {
            continue;
        }

        echo.status = EchoStatus();
        echo.status.state = EchoState::WAITING;
        echo.status.destination = destination;
        echo.status.sent_ms = now_ms;
        echo.sequence = sequence;
        echo.payload_length = payload_length;

        for (size_t i = 0; i < payload_length; i++)
        {
            frame_[ECHO_DATA_OFFSET + i] = static_cast<uint8_t>(i);
        }

        const size_t icmp_length = WriteIcmpEcho(frame_ + PAYLOAD_OFFSET, ICMP_ECHO_REQUEST, static_cast<uint16_t>(ECHO_IDENTIFIER_BASE + slot),
                                                 sequence, frame_ + ECHO_DATA_OFFSET, payload_length);

        SendIPv4(IP_PROTOCOL_ICMP, destination, icmp_length, now_ms, static_cast<int32_t>(slot));

        return static_cast<int32_t>(slot);
    }

    return -1;
}

NetworkStack::EchoStatus NetworkStack::Echo(int32_t slot) const
{
    return ((slot >= 0) && (slot < static_cast<int32_t>(MAX_ECHOES))) ? echoes_[slot].status : EchoStatus();
}

void NetworkStack::FinishEcho(int32_t slot)
{
    if ((slot >= 0) && (slot < static_cast<int32_t>(MAX_ECHOES)))
    {
        echoes_[slot] = EchoSlot();
    }
}

void NetworkStack::CompleteEcho(int32_t echo, EchoState state)
{
    if ((echo < 0) || (echo >= static_cast<int32_t>(MAX_ECHOES)) || (echoes_[echo].status.state != EchoState::WAITING))
    {
        return;
    }

    echoes_[echo].status.state = state;
    Complete();
}

int32_t NetworkStack::StartLookup(const char *name, uint64_t now_ms)
{
    uint32_t index = 0;

    while ((index < MAX_LOOKUPS) && (lookups_[index].status.state != LookupState::FREE))
    {
        index++;
    }

    if (index >= MAX_LOOKUPS)
    {
        return -1;
    }

    LookupSlot &lookup = lookups_[index];

    lookup.status = LookupStatus();
    lookup.status.state = LookupState::WAITING;

    if (!NormalizeDnsName(name, lookup.name))
    {
        CompleteLookup(index, LookupState::BAD_NAME);
        return static_cast<int32_t>(index);
    }

    if (dns_cache_.Lookup(lookup.name, now_ms, lookup.status.address))
    {
        lookup.status.cached = true;
        Increment(Counter::DNS_CACHE_HITS);
        CompleteLookup(index, LookupState::RESOLVED);
        return static_cast<int32_t>(index);
    }

    lookup.server = IPv4Address();

    for (const Binding &binding : bindings_)
    {
        if ((binding.interface != nullptr) && !binding.configuration.address.IsUnspecified() && !binding.configuration.dns_server.IsUnspecified())
        {
            lookup.server = binding.configuration.dns_server;
            break;
        }
    }

    if (lookup.server.IsUnspecified())
    {
        CompleteLookup(index, LookupState::NO_SERVER);
        return static_cast<int32_t>(index);
    }

    lookup.id = static_cast<uint16_t>(Random());
    lookup.port = 0;                    //  so EphemeralPort() doesn't see this lookup's last port as in use
    lookup.port = EphemeralPort();

    SendQuery(index, now_ms);

    return static_cast<int32_t>(index);
}

void NetworkStack::SendQuery(uint32_t index, uint64_t now_ms)
{
    LookupSlot &lookup = lookups_[index];

    const size_t length = WriteDnsQuery(frame_ + UDP_DATA_OFFSET, lookup.id, lookup.name);

    lookup.status.queries++;
    lookup.deadline_ms = now_ms + DNS_RETRY_MS;
    Increment(Counter::DNS_QUERIES_SENT);

    SendUdpFrame(lookup.port, lookup.server, DNS_SERVER_PORT, length, now_ms);
}

void NetworkStack::InputDns(uint32_t index, const uint8_t *data, size_t length, uint64_t now_ms)
{
    LookupSlot &lookup = lookups_[index];
    DnsAnswer answer;

    switch (ParseDnsResponse(data, length, lookup.id, lookup.name, answer))
    {
    case DnsResponseResult::ADDRESS:
        Increment(Counter::DNS_RESPONSES);
        dns_cache_.Insert(lookup.name, answer.address, answer.ttl_seconds, now_ms);
        lookup.status.address = answer.address;
        CompleteLookup(index, LookupState::RESOLVED);
        break;

    case DnsResponseResult::NO_ADDRESS:
        Increment(Counter::DNS_RESPONSES);
        CompleteLookup(index, LookupState::NOT_FOUND);
        break;

    case DnsResponseResult::SERVER_FAILED:
        Increment(Counter::DNS_RESPONSES);
        CompleteLookup(index, LookupState::SERVER_FAILED);
        break;

    //  Anyone can send a datagram to the port: only a matching response ends the lookup.

    case DnsResponseResult::NOT_OURS:
    case DnsResponseResult::MALFORMED:
        Increment(Counter::DNS_RESPONSES_IGNORED);
        break;
    }
}

NetworkStack::LookupStatus NetworkStack::Lookup(int32_t slot) const
{
    return ((slot >= 0) && (slot < static_cast<int32_t>(MAX_LOOKUPS))) ? lookups_[slot].status : LookupStatus();
}

void NetworkStack::FinishLookup(int32_t slot)
{
    if ((slot >= 0) && (slot < static_cast<int32_t>(MAX_LOOKUPS)))
    {
        lookups_[slot].status = LookupStatus();
        lookups_[slot].port = 0;
    }
}

void NetworkStack::CompleteLookup(uint32_t index, LookupState state)
{
    lookups_[index].status.state = state;
    Complete();
}

bool NetworkStack::PortInUse(uint16_t port) const
{
    if (port == DHCP_CLIENT_PORT)
    {
        return true;
    }

    for (const UdpSocket &socket : sockets_)
    {
        if (socket.open && (socket.port == port))
        {
            return true;
        }
    }

    for (const LookupSlot &lookup : lookups_)
    {
        if ((lookup.status.state != LookupState::FREE) && (lookup.port == port))
        {
            return true;
        }
    }

    return false;
}

//  At most MAX_UDP_SOCKETS + MAX_LOOKUPS of the 16,384 are taken, so a free one turns up at once.

uint16_t NetworkStack::EphemeralPort()
{
    uint16_t port;

    do
    {
        port = static_cast<uint16_t>(FIRST_EPHEMERAL_PORT + Random() % EPHEMERAL_PORTS);
    } while (PortInUse(port));

    return port;
}

int32_t NetworkStack::OpenUdp(uint16_t port)
{
    if ((port != 0) && PortInUse(port))
    {
        return -1;
    }

    for (uint32_t i = 0; i < MAX_UDP_SOCKETS; i++)
    {
        UdpSocket &socket = sockets_[i];

        if (!socket.open)
        {
            socket.port = (port != 0) ? port : EphemeralPort();
            socket.open = true;
            socket.head = 0;
            socket.count = 0;
            return static_cast<int32_t>(i);
        }
    }

    return -1;
}

void NetworkStack::CloseUdp(int32_t socket)
{
    if ((socket >= 0) && (socket < static_cast<int32_t>(MAX_UDP_SOCKETS)))
    {
        sockets_[socket].open = false;
        sockets_[socket].port = 0;
        sockets_[socket].count = 0;
    }
}

uint16_t NetworkStack::UdpPort(int32_t socket) const
{
    return ((socket >= 0) && (socket < static_cast<int32_t>(MAX_UDP_SOCKETS)) && sockets_[socket].open) ? sockets_[socket].port : 0;
}

bool NetworkStack::SendUdp(int32_t socket, IPv4Address destination, uint16_t port, const uint8_t *data, size_t length, uint64_t now_ms)
{
    if ((UdpPort(socket) == 0) || (length > MAX_UDP_PAYLOAD) || (port == 0))
    {
        return false;
    }

    memcpy(frame_ + UDP_DATA_OFFSET, data, length);

    return SendUdpFrame(sockets_[socket].port, destination, port, length, now_ms);
}

bool NetworkStack::ReceiveUdp(int32_t socket, uint8_t *data, size_t capacity, size_t &length, IPv4Address &source, uint16_t &port)
{
    if ((UdpPort(socket) == 0) || (sockets_[socket].count == 0))
    {
        return false;
    }

    UdpSocket &open = sockets_[socket];
    const QueuedDatagram &queued = open.queue[open.head];

    length = (queued.length < capacity) ? queued.length : capacity;
    memcpy(data, queued.data, length);
    source = queued.source;
    port = queued.port;

    open.head = (open.head + 1) % UDP_QUEUE_DEPTH;
    open.count--;

    return true;
}

const char *ToString(NetworkStack::EchoState state)
{
    switch (state)
    {
    case NetworkStack::EchoState::FREE:
        return "free";
    case NetworkStack::EchoState::WAITING:
        return "waiting";
    case NetworkStack::EchoState::REPLIED:
        return "replied";
    case NetworkStack::EchoState::UNREACHABLE:
        return "unreachable";
    case NetworkStack::EchoState::NO_ROUTE:
        return "no route";
    case NetworkStack::EchoState::UNRESOLVED:
        return "no ARP reply";
    case NetworkStack::EchoState::NOT_SENT:
        return "not sent";
    }

    return "unknown";
}

const char *ToString(NetworkStack::LookupState state)
{
    switch (state)
    {
    case NetworkStack::LookupState::FREE:
        return "free";
    case NetworkStack::LookupState::WAITING:
        return "waiting";
    case NetworkStack::LookupState::RESOLVED:
        return "resolved";
    case NetworkStack::LookupState::NOT_FOUND:
        return "not found";
    case NetworkStack::LookupState::SERVER_FAILED:
        return "server failed";
    case NetworkStack::LookupState::TIMED_OUT:
        return "timed out";
    case NetworkStack::LookupState::NO_SERVER:
        return "no DNS server";
    case NetworkStack::LookupState::BAD_NAME:
        return "bad name";
    }

    return "unknown";
}

const char *ToString(NetworkStack::Counter counter)
{
    switch (counter)
    {
    case NetworkStack::Counter::FRAMES_RECEIVED:
        return "frames_received";
    case NetworkStack::Counter::FRAMES_NOT_FOR_US:
        return "frames_not_for_us";
    case NetworkStack::Counter::UNKNOWN_ETHERTYPES:
        return "unknown_ethertypes";
    case NetworkStack::Counter::ARP_RECEIVED:
        return "arp_received";
    case NetworkStack::Counter::ARP_MALFORMED:
        return "arp_malformed";
    case NetworkStack::Counter::ARP_REQUESTS_SENT:
        return "arp_requests_sent";
    case NetworkStack::Counter::ARP_REPLIES_SENT:
        return "arp_replies_sent";
    case NetworkStack::Counter::ARP_FAILURES:
        return "arp_failures";
    case NetworkStack::Counter::IP_RECEIVED:
        return "ip_received";
    case NetworkStack::Counter::IP_MALFORMED:
        return "ip_malformed";
    case NetworkStack::Counter::IP_FRAGMENTS_DROPPED:
        return "ip_fragments_dropped";
    case NetworkStack::Counter::IP_NOT_FOR_US:
        return "ip_not_for_us";
    case NetworkStack::Counter::IP_UNKNOWN_PROTOCOLS:
        return "ip_unknown_protocols";
    case NetworkStack::Counter::IP_SENT:
        return "ip_sent";
    case NetworkStack::Counter::IP_NO_ROUTE:
        return "ip_no_route";
    case NetworkStack::Counter::TRANSMIT_FAILURES:
        return "transmit_failures";
    case NetworkStack::Counter::HELD_FRAMES_DROPPED:
        return "held_frames_dropped";
    case NetworkStack::Counter::ICMP_RECEIVED:
        return "icmp_received";
    case NetworkStack::Counter::ICMP_MALFORMED:
        return "icmp_malformed";
    case NetworkStack::Counter::ICMP_ECHOES_ANSWERED:
        return "icmp_echoes_answered";
    case NetworkStack::Counter::ICMP_ECHO_REPLIES:
        return "icmp_echo_replies";
    case NetworkStack::Counter::ICMP_ERRORS_RECEIVED:
        return "icmp_errors_received";
    case NetworkStack::Counter::UDP_RECEIVED:
        return "udp_received";
    case NetworkStack::Counter::UDP_MALFORMED:
        return "udp_malformed";
    case NetworkStack::Counter::UDP_NO_PORT:
        return "udp_no_port";
    case NetworkStack::Counter::UDP_QUEUE_DROPS:
        return "udp_queue_drops";
    case NetworkStack::Counter::UDP_SENT:
        return "udp_sent";
    case NetworkStack::Counter::DHCP_MALFORMED:
        return "dhcp_malformed";
    case NetworkStack::Counter::DHCP_LEASES:
        return "dhcp_leases";
    case NetworkStack::Counter::DHCP_RENEWALS:
        return "dhcp_renewals";
    case NetworkStack::Counter::DHCP_LEASES_LOST:
        return "dhcp_leases_lost";
    case NetworkStack::Counter::DNS_QUERIES_SENT:
        return "dns_queries_sent";
    case NetworkStack::Counter::DNS_RESPONSES:
        return "dns_responses";
    case NetworkStack::Counter::DNS_RESPONSES_IGNORED:
        return "dns_responses_ignored";
    case NetworkStack::Counter::DNS_CACHE_HITS:
        return "dns_cache_hits";
    case NetworkStack::Counter::COUNT:
        break;
    }

    return "unknown";
}
