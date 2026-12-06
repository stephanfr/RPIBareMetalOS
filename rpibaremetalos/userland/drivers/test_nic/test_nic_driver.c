// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The test NIC: serves the test-nic channel's packet rings (packet_ring.h) with no device behind them.  It echoes the
//      kernel's test frames, plays the host 10.0.2.2 for its IPv4 stack -- with a DHCP server, a DNS server and a UDP
//      echo -- and on request generates frames, pings the kernel, sends it malformed frames or breaks the ring
//      protocol, so `test net` can check the kernel's side of the rings and its stack, its recovery from a driver
//      killed mid-burst, and its handling of a hostile one.

#include "packet_ring.h"
#include "system_calls.h"

#define GENERATE_POLL_US    1000

#define ETHERNET_HEADER     14
#define ETHERTYPE_IPV4      0x0800
#define ETHERTYPE_ARP       0x0806
#define ARP_SIZE            28
#define IP_HEADER           20
#define ICMP_HEADER         8
#define ICMP_ECHO_REPLY     0
#define ICMP_UNREACHABLE    3
#define ICMP_CODE_PROTOCOL  2
#define ICMP_CODE_PORT      3
#define ICMP_REDIRECT       5
#define ICMP_REDIRECT_HOST  1
#define ICMP_ECHO_REQUEST   8
#define PING_PAYLOAD        32
#define LOCAL_NETWORK       0x0A000200U     /* 10.0.2.0/24 */
#define LOCAL_MASK          0xFFFFFF00U
#define BROADCAST_ADDRESS   0xFFFFFFFFU
#define IP_PROTOCOL_ICMP    1
#define IP_PROTOCOL_UDP     17
#define IP_PROTOCOL_UNKNOWN 253     /* reserved for experiments (RFC 3692) */
#define UDP_HEADER          8

#define DHCP_SERVER_PORT    67
#define DHCP_CLIENT_PORT    68
#define DHCP_FIXED          236
#define DHCP_OPTIONS        240     /* after the magic cookie */
#define DHCP_REPLY_SIZE     300
#define DHCP_MAGIC_COOKIE   0x63825363U
#define DHCP_FLAG_BROADCAST 0x8000
#define DHCP_DISCOVER       1
#define DHCP_OFFER          2
#define DHCP_REQUEST        3
#define DHCP_ACK            5
#define DHCP_NAK            6
#define DHCP_RELEASE        7

#define DNS_PORT            53
#define DNS_HEADER          12
#define DNS_MAX_MESSAGE     512

typedef struct TestNic
{
    uint32_t channel;
    uint8_t *page;
    uint8_t *data;
    uint32_t tx_tail;
    uint32_t rx_head;
    uint32_t received_since_post;
    uint32_t generate_remaining;
    uint32_t generate_length;
    uint32_t generate_sequence;
    uint32_t discard_remaining;
    uint32_t ping_pending;
    uint32_t ping_count;
    uint32_t ping_target;
    uint32_t lease_seconds;
    uint32_t naks_remaining;
    uint32_t fragment_remaining;
    uint32_t refuse_remaining;
    uint32_t redirect_remaining;
    uint16_t ip_identification;
    TestNicReply counters;
} TestNic;

//  The kernel's interface takes the NIC's address; the peer is the host at the far end of the wire.

static const uint8_t NIC_MAC[PACKET_RING_MAC_LENGTH] = {0x02, 0x54, 0x4E, 0x00, 0x00, 0x01};
static const uint8_t PEER_MAC[PACKET_RING_MAC_LENGTH] = {0x02, 0x54, 0x4E, 0x00, 0x00, 0x02};
static const uint8_t ROUTER_MAC[PACKET_RING_MAC_LENGTH] = {0x02, 0x54, 0x4E, 0x00, 0x00, 0x03};
static const uint8_t BROADCAST_MAC[PACKET_RING_MAC_LENGTH] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static void Copy(uint8_t *to, const volatile uint8_t *from, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++)
    {
        to[i] = from[i];
    }
}

static void Zero(uint8_t *to, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++)
    {
        to[i] = 0;
    }
}

static uint32_t Load16(const uint8_t *at)
{
    return ((uint32_t)at[0] << 8) | at[1];
}

static uint32_t Load32(const uint8_t *at)
{
    return ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | at[3];
}

static void Store16(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value >> 8);
    at[1] = (uint8_t)value;
}

static void Store32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value >> 24);
    at[1] = (uint8_t)(value >> 16);
    at[2] = (uint8_t)(value >> 8);
    at[3] = (uint8_t)value;
}

static uint32_t Sum(uint32_t sum, const uint8_t *data, uint32_t length)
{
    uint32_t i = 0;

    for (; i + 1 < length; i += 2)
    {
        sum += Load16(data + i);
        sum = (sum & 0xFFFF) + (sum >> 16);
    }

    if (i < length)
    {
        sum += (uint32_t)data[i] << 8;
        sum = (sum & 0xFFFF) + (sum >> 16);
    }

    return sum;
}

static uint32_t Fold(uint32_t sum)
{
    while (sum >> 16)
    {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }

    return ~sum & 0xFFFF;
}

static uint32_t Checksum(const uint8_t *data, uint32_t length)
{
    return Fold(Sum(0, data, length));
}

//  Over a UDP datagram that holds its own checksum, 0 when the checksum is right.

static uint32_t UdpChecksum(uint32_t source, uint32_t destination, const uint8_t *udp, uint32_t length)
{
    uint8_t pseudo[12];

    Store32(pseudo, source);
    Store32(pseudo + 4, destination);
    pseudo[8] = 0;
    pseudo[9] = IP_PROTOCOL_UDP;
    Store16(pseudo + 10, length);

    return Fold(Sum(Sum(0, pseudo, sizeof(pseudo)), udp, length));
}

static volatile uint32_t *Index(const TestNic *nic, uint32_t offset)
{
    return (volatile uint32_t *)(nic->data + offset);
}

static uint8_t *Slot(const TestNic *nic, uint32_t ring_offset, uint32_t count)
{
    return nic->data + ring_offset + (count & (PACKET_RING_SLOTS - 1)) * PACKET_RING_SLOT_SIZE;
}

static void PostStatus(const TestNic *nic, uint32_t link_up)
{
    PacketRingStatusPost status = {PACKET_RING_POST_STATUS, link_up, PACKET_RING_MAX_FRAME - 14, {0}, {0}};

    Copy(status.mac, NIC_MAC, PACKET_RING_MAC_LENGTH);
    sc_ChannelPost(nic->channel, &status, sizeof(status));
}

static int ReceiveRingHasRoom(const TestNic *nic)
{
    return (nic->rx_head - __atomic_load_n(Index(nic, PACKET_RING_RX_TAIL_OFFSET), __ATOMIC_ACQUIRE)) < PACKET_RING_SLOTS;
}

//  The caller has checked there is room.

static uint8_t *NextReceiveFrame(TestNic *nic, uint32_t length)
{
    uint8_t *slot = Slot(nic, PACKET_RING_RX_OFFSET, nic->rx_head);

    *(volatile uint16_t *)slot = (uint16_t)length;

    return slot + PACKET_RING_FRAME_OFFSET;
}

static void PublishReceived(TestNic *nic)
{
    nic->rx_head++;
    nic->received_since_post++;
    __atomic_store_n(Index(nic, PACKET_RING_RX_HEAD_OFFSET), nic->rx_head, __ATOMIC_RELEASE);
}

//  'frame' (a whole frame of 'length' bytes) to the kernel, if the ring has room.

static void Deliver(TestNic *nic, const uint8_t *frame, uint32_t length)
{
    if (!ReceiveRingHasRoom(nic))
    {
        nic->counters.frames_dropped++;
        return;
    }

    Copy(NextReceiveFrame(nic, length), frame, length);
    PublishReceived(nic);
}

static void EthernetHeader(uint8_t *frame, const uint8_t *destination, const uint8_t *source, uint32_t ethertype)
{
    Copy(frame, destination, PACKET_RING_MAC_LENGTH);
    Copy(frame + PACKET_RING_MAC_LENGTH, source, PACKET_RING_MAC_LENGTH);
    Store16(frame + 12, ethertype);
}

static void IPHeader(TestNic *nic, uint8_t *ip, uint32_t protocol, uint32_t source, uint32_t destination, uint32_t payload_length)
{
    ip[0] = 0x45;
    ip[1] = 0;
    Store16(ip + 2, IP_HEADER + payload_length);
    Store16(ip + 4, nic->ip_identification++);
    Store16(ip + 6, 0);
    ip[8] = 64;
    ip[9] = (uint8_t)protocol;
    Store16(ip + 10, 0);
    Store32(ip + 12, source);
    Store32(ip + 16, destination);
    Store16(ip + 10, Checksum(ip, IP_HEADER));
}

static uint32_t ArpFrame(uint8_t *frame, uint32_t operation, const uint8_t *destination, const uint8_t *target_mac, uint32_t target)
{
    uint8_t *arp = frame + ETHERNET_HEADER;

    Zero(frame, 60);
    EthernetHeader(frame, destination, PEER_MAC, ETHERTYPE_ARP);
    Store16(arp, 1);
    Store16(arp + 2, ETHERTYPE_IPV4);
    arp[4] = PACKET_RING_MAC_LENGTH;
    arp[5] = 4;
    Store16(arp + 6, operation);
    Copy(arp + 8, PEER_MAC, PACKET_RING_MAC_LENGTH);
    Store32(arp + 14, TEST_NIC_PEER_ADDRESS);
    Copy(arp + 18, target_mac, PACKET_RING_MAC_LENGTH);
    Store32(arp + 24, target);

    return 60;
}

static uint32_t EchoFrame(TestNic *nic, uint8_t *frame, uint32_t type, uint32_t source, uint32_t destination, uint32_t sequence)
{
    uint8_t *icmp = frame + ETHERNET_HEADER + IP_HEADER;

    EthernetHeader(frame, NIC_MAC, PEER_MAC, ETHERTYPE_IPV4);
    icmp[0] = (uint8_t)type;
    icmp[1] = 0;
    Store16(icmp + 2, 0);
    Store16(icmp + 4, TEST_NIC_PING_IDENTIFIER);
    Store16(icmp + 6, sequence);

    for (uint32_t i = 0; i < PING_PAYLOAD; i++)
    {
        icmp[ICMP_HEADER + i] = (uint8_t)(0x40 + i);
    }

    Store16(icmp + 2, Checksum(icmp, ICMP_HEADER + PING_PAYLOAD));
    IPHeader(nic, frame + ETHERNET_HEADER, 1, source, destination, ICMP_HEADER + PING_PAYLOAD);

    return ETHERNET_HEADER + IP_HEADER + ICMP_HEADER + PING_PAYLOAD;
}

static void SendPings(TestNic *nic)
{
    uint8_t frame[128];

    for (uint32_t sequence = 1; sequence <= nic->ping_count; sequence++)
    {
        Deliver(nic, frame, EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, nic->ping_target, sequence));
    }

    nic->ping_pending = 0;
}

static void HandleArp(TestNic *nic, const uint8_t *frame, uint32_t length)
{
    const uint8_t *arp = frame + ETHERNET_HEADER;
    uint8_t reply[64];

    if ((length < ETHERNET_HEADER + ARP_SIZE) || (Load16(arp) != 1) || (Load16(arp + 2) != ETHERTYPE_IPV4) ||
        (arp[4] != PACKET_RING_MAC_LENGTH) || (arp[5] != 4))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint32_t operation = Load16(arp + 6);
    const uint32_t sender = Load32(arp + 14);
    const uint32_t target = Load32(arp + 24);

    if ((operation == 1) && (target == TEST_NIC_PEER_ADDRESS))
    {
        Deliver(nic, reply, ArpFrame(reply, 2, arp + 8, arp + 8, sender));
        nic->counters.arp_answered++;
    }
    else if ((operation == 1) && (target == TEST_NIC_ROUTER_ADDRESS))
    {
        const uint32_t reply_length = ArpFrame(reply, 2, arp + 8, arp + 8, sender);

        Copy(reply + PACKET_RING_MAC_LENGTH, ROUTER_MAC, PACKET_RING_MAC_LENGTH);
        Copy(reply + ETHERNET_HEADER + 8, ROUTER_MAC, PACKET_RING_MAC_LENGTH);
        Store32(reply + ETHERNET_HEADER + 14, TEST_NIC_ROUTER_ADDRESS);
        Deliver(nic, reply, reply_length);
        nic->counters.arp_answered++;
    }
    else if ((operation == 2) && nic->ping_pending && (sender == nic->ping_target))
    {
        SendPings(nic);
    }
    else
    {
        nic->counters.frames_ignored++;
    }
}

//  An echo request the kernel sent: answered as the host it was for, or with host unreachable from the gateway.

//  As a gateway that knows a better one for the destination of the datagram in 'frame'.

static void SendRedirect(TestNic *nic, const uint8_t *frame, uint32_t source)
{
    uint8_t answer[128];
    uint8_t *icmp = answer + ETHERNET_HEADER + IP_HEADER;
    const uint32_t quoted = IP_HEADER + ICMP_HEADER;

    EthernetHeader(answer, frame + PACKET_RING_MAC_LENGTH, PEER_MAC, ETHERTYPE_IPV4);
    icmp[0] = ICMP_REDIRECT;
    icmp[1] = ICMP_REDIRECT_HOST;
    Store16(icmp + 2, 0);
    Store32(icmp + 4, TEST_NIC_ROUTER_ADDRESS);
    Copy(icmp + ICMP_HEADER, frame + ETHERNET_HEADER, quoted);
    Store16(icmp + 2, Checksum(icmp, ICMP_HEADER + quoted));
    IPHeader(nic, answer + ETHERNET_HEADER, 1, TEST_NIC_PEER_ADDRESS, source, ICMP_HEADER + quoted);
    Deliver(nic, answer, ETHERNET_HEADER + IP_HEADER + ICMP_HEADER + quoted);
}

static void AnswerEcho(TestNic *nic, const uint8_t *frame, uint32_t length, uint32_t source, uint32_t destination)
{
    uint8_t answer[PACKET_RING_MAX_FRAME];
    uint8_t *icmp = answer + ETHERNET_HEADER + IP_HEADER;

    if (destination == TEST_NIC_UNREACHABLE_ADDRESS)
    {
        const uint32_t quoted = IP_HEADER + ICMP_HEADER;

        EthernetHeader(answer, frame + PACKET_RING_MAC_LENGTH, PEER_MAC, ETHERTYPE_IPV4);
        icmp[0] = ICMP_UNREACHABLE;
        icmp[1] = 1;
        Zero(icmp + 2, 6);
        Copy(icmp + ICMP_HEADER, frame + ETHERNET_HEADER, quoted);
        Store16(icmp + 2, Checksum(icmp, ICMP_HEADER + quoted));
        IPHeader(nic, answer + ETHERNET_HEADER, 1, TEST_NIC_PEER_ADDRESS, source, ICMP_HEADER + quoted);
        Deliver(nic, answer, ETHERNET_HEADER + IP_HEADER + ICMP_HEADER + quoted);
        nic->counters.echoes_answered++;
        return;
    }

    if ((destination != TEST_NIC_PEER_ADDRESS) && ((destination & LOCAL_MASK) == LOCAL_NETWORK))
    {
        nic->counters.frames_ignored++;
        return;
    }

    if ((nic->redirect_remaining > 0) && ((destination & LOCAL_MASK) != LOCAL_NETWORK))
    {
        nic->redirect_remaining--;
        SendRedirect(nic, frame, source);
    }

    const uint32_t icmp_length = Load16(frame + ETHERNET_HEADER + 2) - IP_HEADER;

    Copy(answer, frame, length);
    EthernetHeader(answer, frame + PACKET_RING_MAC_LENGTH, PEER_MAC, ETHERTYPE_IPV4);
    icmp[0] = ICMP_ECHO_REPLY;
    Store16(icmp + 2, 0);
    Store16(icmp + 2, Checksum(icmp, icmp_length));
    IPHeader(nic, answer + ETHERNET_HEADER, 1, destination, source, icmp_length);
    Deliver(nic, answer, ETHERNET_HEADER + IP_HEADER + icmp_length);
    nic->counters.echoes_answered++;
}

static void HandleIcmp(TestNic *nic, const uint8_t *frame, uint32_t length, uint32_t total, uint32_t source, uint32_t destination)
{
    const uint8_t *icmp = frame + ETHERNET_HEADER + IP_HEADER;

    if ((total < IP_HEADER + ICMP_HEADER) || (Checksum(icmp, total - IP_HEADER) != 0))
    {
        nic->counters.frames_ignored++;
        return;
    }

    if (icmp[0] == ICMP_ECHO_REQUEST)
    {
        AnswerEcho(nic, frame, length, source, destination);
    }
    else if ((icmp[0] == ICMP_ECHO_REPLY) && (Load16(icmp + 4) == TEST_NIC_PING_IDENTIFIER) && (source == nic->ping_target) &&
             (destination == TEST_NIC_PEER_ADDRESS))
    {
        nic->counters.ping_replies++;
    }
    else if ((icmp[0] == ICMP_UNREACHABLE) && (icmp[1] == ICMP_CODE_PORT) && (destination == TEST_NIC_PEER_ADDRESS))
    {
        nic->counters.port_unreachables++;
    }
    else if ((icmp[0] == ICMP_UNREACHABLE) && (icmp[1] == ICMP_CODE_PROTOCOL) && (destination == TEST_NIC_PEER_ADDRESS))
    {
        nic->counters.protocol_unreachables++;
    }
    else
    {
        nic->counters.frames_ignored++;
    }
}

//  'data_length' bytes at 'offset' of what the IPv4 packet in 'whole' carries, as a fragment of it.

static void DeliverFragment(TestNic *nic, const uint8_t *whole, uint32_t offset, uint32_t data_length, int more)
{
    uint32_t length = ETHERNET_HEADER + IP_HEADER + data_length;

    length = (length < 60) ? 60 : length;

    if (!ReceiveRingHasRoom(nic))
    {
        nic->counters.frames_dropped++;
        return;
    }

    uint8_t *fragment = NextReceiveFrame(nic, length);
    uint8_t *ip = fragment + ETHERNET_HEADER;

    Zero(fragment, length);
    Copy(fragment, whole, ETHERNET_HEADER + IP_HEADER);
    Copy(ip + IP_HEADER, whole + ETHERNET_HEADER + IP_HEADER + offset, data_length);
    Store16(ip + 2, IP_HEADER + data_length);
    Store16(ip + 6, (more ? 0x2000 : 0) | (offset / 8));
    Store16(ip + 10, 0);
    Store16(ip + 10, Checksum(ip, IP_HEADER));
    PublishReceived(nic);
}

//  A datagram from the peer to the kernel at 'destination_mac'.

static void SendUdp(TestNic *nic, const uint8_t *destination_mac, uint32_t destination, uint32_t source_port, uint32_t destination_port,
                    const uint8_t *payload, uint32_t payload_length)
{
    uint8_t frame[PACKET_RING_MAX_FRAME];
    uint8_t *udp = frame + ETHERNET_HEADER + IP_HEADER;
    const uint32_t udp_length = UDP_HEADER + payload_length;
    uint32_t length = ETHERNET_HEADER + IP_HEADER + udp_length;

    if (length > PACKET_RING_MAX_FRAME)
    {
        return;
    }

    EthernetHeader(frame, destination_mac, PEER_MAC, ETHERTYPE_IPV4);
    Store16(udp, source_port);
    Store16(udp + 2, destination_port);
    Store16(udp + 4, udp_length);
    Store16(udp + 6, 0);
    Copy(udp + UDP_HEADER, payload, payload_length);

    const uint32_t checksum = UdpChecksum(TEST_NIC_PEER_ADDRESS, destination, udp, udp_length);

    Store16(udp + 6, (checksum == 0) ? 0xFFFF : checksum);
    IPHeader(nic, frame + ETHERNET_HEADER, IP_PROTOCOL_UDP, TEST_NIC_PEER_ADDRESS, destination, udp_length);

    if ((nic->fragment_remaining > 0) && (udp_length > 16))
    {
        const uint32_t first = (udp_length / 2) & ~7U;

        nic->fragment_remaining--;
        DeliverFragment(nic, frame, first, udp_length - first, 0);
        DeliverFragment(nic, frame, 0, first, 1);
        return;
    }

    if (length < 60)
    {
        Zero(frame + length, 60 - length);
        length = 60;
    }

    Deliver(nic, frame, length);
}

static uint32_t PutOption(uint8_t *at, uint32_t code, uint32_t value, uint32_t length)
{
    at[0] = (uint8_t)code;
    at[1] = (uint8_t)length;

    if (length == 1)
    {
        at[2] = (uint8_t)value;
    }
    else
    {
        Store32(at + 2, value);
    }

    return 2 + length;
}

//  The one lease: OFFER for a DISCOVER, ACK or NAK for a REQUEST, a count for a RELEASE.

static void Dhcp(TestNic *nic, const uint8_t *frame, const uint8_t *message, uint32_t length)
{
    uint32_t type = 0;
    uint32_t requested = 0;
    uint32_t server = 0;

    if ((length < DHCP_OPTIONS) || (message[0] != 1) || (message[1] != 1) || (message[2] != PACKET_RING_MAC_LENGTH) ||
        (Load32(message + DHCP_FIXED) != DHCP_MAGIC_COOKIE))
    {
        nic->counters.frames_ignored++;
        return;
    }

    for (uint32_t at = DHCP_OPTIONS; (at < length) && (message[at] != 255);)
    {
        if (message[at] == 0)
        {
            at++;
            continue;
        }

        if ((at + 2 > length) || (at + 2 + message[at + 1] > length))
        {
            break;
        }

        const uint32_t option_length = message[at + 1];

        if ((message[at] == 53) && (option_length == 1))
        {
            type = message[at + 2];
        }
        else if ((message[at] == 50) && (option_length == 4))
        {
            requested = Load32(message + at + 2);
        }
        else if ((message[at] == 54) && (option_length == 4))
        {
            server = Load32(message + at + 2);
        }

        at += 2 + option_length;
    }

    const uint32_t client_address = Load32(message + 12);
    uint32_t reply_type;

    switch (type)
    {
    case DHCP_DISCOVER:
        reply_type = DHCP_OFFER;
        nic->counters.dhcp_offers++;
        break;

    case DHCP_REQUEST:
        if ((server != 0) && (server != TEST_NIC_PEER_ADDRESS))
        {
            nic->counters.frames_ignored++;
            return;
        }

        /*  Selecting names this server; renewing and rebinding carry the address in ciaddr; INIT-REBOOT asks for it
            from no address, naming no server.  */

        if ((nic->naks_remaining == 0) && (((server == TEST_NIC_PEER_ADDRESS) && (requested == TEST_NIC_LEASE_ADDRESS)) ||
                                           ((server == 0) && (client_address == TEST_NIC_LEASE_ADDRESS)) ||
                                           ((server == 0) && (client_address == 0) && (requested == TEST_NIC_LEASE_ADDRESS))))
        {
            reply_type = DHCP_ACK;
            nic->counters.dhcp_acks++;
        }
        else
        {
            nic->naks_remaining -= (nic->naks_remaining > 0) ? 1 : 0;
            reply_type = DHCP_NAK;
            nic->counters.dhcp_naks++;
        }
        break;

    case DHCP_RELEASE:
        if (client_address == TEST_NIC_LEASE_ADDRESS)
        {
            nic->counters.dhcp_releases++;
        }
        return;

    default:
        nic->counters.frames_ignored++;
        return;
    }

    uint8_t reply[DHCP_REPLY_SIZE];
    uint32_t at = DHCP_OPTIONS;

    Zero(reply, sizeof(reply));
    reply[0] = 2;
    reply[1] = 1;
    reply[2] = PACKET_RING_MAC_LENGTH;
    Copy(reply + 4, message + 4, 4);            /* xid */
    Copy(reply + 10, message + 10, 2);          /* flags */
    Copy(reply + 12, message + 12, 4);          /* ciaddr */
    Store32(reply + 16, (reply_type == DHCP_NAK) ? 0 : TEST_NIC_LEASE_ADDRESS);
    Copy(reply + 28, message + 28, 16);         /* chaddr */
    Store32(reply + DHCP_FIXED, DHCP_MAGIC_COOKIE);

    at += PutOption(reply + at, 53, reply_type, 1);
    at += PutOption(reply + at, 54, TEST_NIC_PEER_ADDRESS, 4);

    if (reply_type != DHCP_NAK)
    {
        at += PutOption(reply + at, 51, nic->lease_seconds, 4);
        at += PutOption(reply + at, 1, LOCAL_MASK, 4);
        at += PutOption(reply + at, 3, TEST_NIC_PEER_ADDRESS, 4);
        at += PutOption(reply + at, 6, TEST_NIC_PEER_ADDRESS, 4);
    }

    reply[at] = 255;

    //  A client with no address yet, or that asks, gets a broadcast; a NAK always is one.

    const int broadcast = (reply_type == DHCP_NAK) || (client_address == 0) || ((Load16(message + 10) & DHCP_FLAG_BROADCAST) != 0);

    SendUdp(nic, broadcast ? BROADCAST_MAC : message + 28, broadcast ? BROADCAST_ADDRESS : client_address, DHCP_SERVER_PORT,
            DHCP_CLIENT_PORT, reply, sizeof(reply));
}

static uint8_t Lower(uint8_t c)
{
    return ((c >= 'A') && (c <= 'Z')) ? (uint8_t)(c - 'A' + 'a') : c;
}

//  Whether the uncompressed name at 'name' (labels, then a zero) is TEST_NIC_DNS_NAME; its length in *length.

static int IsOurName(const uint8_t *name, uint32_t available, uint32_t *length)
{
    static const char OURS[] = TEST_NIC_DNS_NAME;
    uint32_t at = 0;
    uint32_t matched = 0;
    int same = 1;

    for (;;)
    {
        if (at >= available)
        {
            return -1;
        }

        const uint32_t label = name[at];

        if (label == 0)
        {
            *length = at + 1;
            return same && (OURS[matched] == '\0');
        }

        if ((label > 63) || (at + 1 + label > available))
        {
            return -1;
        }

        if ((matched > 0) && same)
        {
            same = (OURS[matched] == '.');
            matched += same;
        }

        for (uint32_t i = 0; (i < label) && same; i++)
        {
            same = (Lower(name[at + 1 + i]) == (uint8_t)OURS[matched]);
            matched += same;
        }

        at += 1 + label;
    }
}

//  An A record for TEST_NIC_DNS_NAME; a name error for anything else.

static void Dns(TestNic *nic, const uint8_t *frame, uint32_t source, uint32_t port, const uint8_t *query, uint32_t length)
{
    uint8_t response[DNS_MAX_MESSAGE];
    uint32_t name_length = 0;

    if ((length < DNS_HEADER + 5) || (length > DNS_MAX_MESSAGE) || ((Load16(query + 2) & 0x8000) != 0) || (Load16(query + 4) != 1))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const int ours = IsOurName(query + DNS_HEADER, length - DNS_HEADER, &name_length);
    const uint32_t question = DNS_HEADER + name_length + 4;

    if ((ours < 0) || (question > length))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const int answer = ours && (Load16(query + DNS_HEADER + name_length) == 1) && (Load16(query + DNS_HEADER + name_length + 2) == 1);
    uint32_t size = question;

    Copy(response, query, question);
    Store16(response + 2, 0x8180 | (answer ? 0 : 3));   /* response, recursion desired and available; name error */
    Store16(response + 6, answer ? 1 : 0);
    Store16(response + 8, 0);
    Store16(response + 10, 0);

    if (answer)
    {
        uint8_t *record = response + question;

        Store16(record, 0xC000 | DNS_HEADER);           /* the question's name */
        Store16(record + 2, 1);
        Store16(record + 4, 1);
        Store32(record + 6, TEST_NIC_DNS_TTL);
        Store16(record + 10, 4);
        Store32(record + 12, TEST_NIC_PEER_ADDRESS);
        size += 16;
    }

    SendUdp(nic, frame + PACKET_RING_MAC_LENGTH, source, DNS_PORT, port, response, size);
    nic->counters.dns_answered++;
}

//  The UDP datagram in 'frame' isn't served.

static void SendPortUnreachable(TestNic *nic, const uint8_t *frame, uint32_t source)
{
    uint8_t answer[128];
    uint8_t *icmp = answer + ETHERNET_HEADER + IP_HEADER;
    const uint32_t quoted = IP_HEADER + UDP_HEADER;

    EthernetHeader(answer, frame + PACKET_RING_MAC_LENGTH, PEER_MAC, ETHERTYPE_IPV4);
    icmp[0] = ICMP_UNREACHABLE;
    icmp[1] = ICMP_CODE_PORT;
    Zero(icmp + 2, 6);
    Copy(icmp + ICMP_HEADER, frame + ETHERNET_HEADER, quoted);
    Store16(icmp + 2, Checksum(icmp, ICMP_HEADER + quoted));
    IPHeader(nic, answer + ETHERNET_HEADER, 1, TEST_NIC_PEER_ADDRESS, source, ICMP_HEADER + quoted);
    Deliver(nic, answer, ETHERNET_HEADER + IP_HEADER + ICMP_HEADER + quoted);
}

static void HandleUdp(TestNic *nic, const uint8_t *frame, uint32_t total, uint32_t source, uint32_t destination)
{
    const uint8_t *udp = frame + ETHERNET_HEADER + IP_HEADER;

    if (total < IP_HEADER + UDP_HEADER)
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint32_t udp_length = Load16(udp + 4);

    if ((udp_length < UDP_HEADER) || (udp_length > total - IP_HEADER) ||
        ((Load16(udp + 6) != 0) && (UdpChecksum(source, destination, udp, udp_length) != 0)))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint32_t source_port = Load16(udp);
    const uint32_t destination_port = Load16(udp + 2);
    const uint8_t *payload = udp + UDP_HEADER;
    const uint32_t payload_length = udp_length - UDP_HEADER;

    if ((destination_port == DHCP_SERVER_PORT) && (source_port == DHCP_CLIENT_PORT))
    {
        Dhcp(nic, frame, payload, payload_length);
    }
    else if ((nic->refuse_remaining > 0) && (destination == TEST_NIC_PEER_ADDRESS) &&
             ((destination_port == DNS_PORT) || (destination_port == TEST_NIC_ECHO_PORT)))
    {
        nic->refuse_remaining--;
        SendPortUnreachable(nic, frame, source);
    }
    else if ((destination == TEST_NIC_PEER_ADDRESS) && (destination_port == DNS_PORT))
    {
        Dns(nic, frame, source, source_port, payload, payload_length);
    }
    else if ((destination == TEST_NIC_PEER_ADDRESS) && (destination_port == TEST_NIC_ECHO_PORT))
    {
        SendUdp(nic, frame + PACKET_RING_MAC_LENGTH, source, TEST_NIC_ECHO_PORT, source_port, payload, payload_length);
        nic->counters.udp_echoed++;
    }
    else
    {
        nic->counters.frames_ignored++;
    }
}

//  The kernel's stack sends no options, so anything else isn't from it.

static void HandleIPv4(TestNic *nic, const uint8_t *frame, uint32_t length)
{
    const uint8_t *ip = frame + ETHERNET_HEADER;

    if ((length < ETHERNET_HEADER + IP_HEADER) || (ip[0] != 0x45) || (Checksum(ip, IP_HEADER) != 0))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint32_t total = Load16(ip + 2);

    if ((total < IP_HEADER) || (total > length - ETHERNET_HEADER))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint32_t source = Load32(ip + 12);
    const uint32_t destination = Load32(ip + 16);
    uint32_t matching = 0;

    for (uint32_t i = 0; i < PACKET_RING_MAC_LENGTH; i++)
    {
        matching += (frame[i] == ROUTER_MAC[i]) ? 1 : 0;
    }

    nic->counters.frames_via_router += (matching == PACKET_RING_MAC_LENGTH) ? 1 : 0;

    switch (ip[9])
    {
    case IP_PROTOCOL_ICMP:
        HandleIcmp(nic, frame, length, total, source, destination);
        break;

    case IP_PROTOCOL_UDP:
        HandleUdp(nic, frame, total, source, destination);
        break;

    default:
        nic->counters.frames_ignored++;
        break;
    }
}

static void Echo(TestNic *nic, const uint8_t *frame, uint32_t length)
{
    if (!ReceiveRingHasRoom(nic))
    {
        nic->counters.frames_dropped++;
        return;
    }

    uint8_t *echo = NextReceiveFrame(nic, length);

    Copy(echo, frame + PACKET_RING_MAC_LENGTH, PACKET_RING_MAC_LENGTH);
    Copy(echo + PACKET_RING_MAC_LENGTH, frame, PACKET_RING_MAC_LENGTH);
    Copy(echo + 2 * PACKET_RING_MAC_LENGTH, frame + 2 * PACKET_RING_MAC_LENGTH, length - 2 * PACKET_RING_MAC_LENGTH);
    PublishReceived(nic);
    nic->counters.frames_echoed++;
}

static void HandleTransmitted(TestNic *nic)
{
    const uint32_t head = __atomic_load_n(Index(nic, PACKET_RING_TX_HEAD_OFFSET), __ATOMIC_ACQUIRE);
    uint8_t frame[PACKET_RING_MAX_FRAME];

    while (nic->tx_tail != head)
    {
        const uint8_t *slot = Slot(nic, PACKET_RING_TX_OFFSET, nic->tx_tail);
        const uint32_t length = *(const volatile uint16_t *)slot;

        if ((length < PACKET_RING_MIN_FRAME) || (length > PACKET_RING_MAX_FRAME))
        {
            nic->counters.bad_frames++;
        }
        else if (nic->discard_remaining > 0)
        {
            nic->discard_remaining--;
            nic->counters.frames_discarded++;
        }
        else
        {
            Copy(frame, slot + PACKET_RING_FRAME_OFFSET, length);

            switch (Load16(frame + 12))
            {
            case TEST_NIC_ETHERTYPE:
                Echo(nic, frame, length);
                break;

            case ETHERTYPE_ARP:
                HandleArp(nic, frame, length);
                break;

            case ETHERTYPE_IPV4:
                HandleIPv4(nic, frame, length);
                break;

            default:
                nic->counters.frames_ignored++;
                break;
            }
        }

        nic->tx_tail++;
        __atomic_store_n(Index(nic, PACKET_RING_TX_TAIL_OFFSET), nic->tx_tail, __ATOMIC_RELEASE);
    }
}

static void Generate(TestNic *nic)
{
    while ((nic->generate_remaining > 0) && ReceiveRingHasRoom(nic))
    {
        const uint32_t length = nic->generate_length;
        const uint32_t sequence = nic->generate_sequence;
        uint8_t *frame = NextReceiveFrame(nic, length);

        Copy(frame, NIC_MAC, PACKET_RING_MAC_LENGTH);
        Copy(frame + PACKET_RING_MAC_LENGTH, PEER_MAC, PACKET_RING_MAC_LENGTH);
        frame[12] = (uint8_t)(TEST_NIC_ETHERTYPE >> 8);
        frame[13] = (uint8_t)TEST_NIC_ETHERTYPE;

        for (uint32_t i = 14; i < length; i++)
        {
            const uint32_t offset = i - 14;

            frame[i] = (offset < 4) ? (uint8_t)(sequence >> (8 * offset)) : (uint8_t)(sequence + offset);
        }

        PublishReceived(nic);
        nic->generate_sequence++;
        nic->generate_remaining--;
        nic->counters.frames_generated++;
    }
}

//  Each malformation of TEST_NIC_HOSTILE_*, on an echo request from the peer to 'target'.

static void SendHostile(TestNic *nic, uint32_t target)
{
    uint8_t frame[128];
    uint8_t *ip = frame + ETHERNET_HEADER;
    uint8_t *icmp = ip + IP_HEADER;
    uint32_t length;

#define REDO_IP_CHECKSUM()                          \
    do                                              \
    {                                               \
        Store16(ip + 10, 0);                        \
        Store16(ip + 10, Checksum(ip, IP_HEADER));  \
    } while (0)

    length = EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 1);
    ip[10] ^= 0xFF;
    Deliver(nic, frame, length);

    length = EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 2);
    Store16(ip + 2, 1000);
    REDO_IP_CHECKSUM();
    Deliver(nic, frame, length);

    length = EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 3);
    ip[0] = 0x44;
    REDO_IP_CHECKSUM();
    Deliver(nic, frame, length);

    length = EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 4);
    ip[0] = 0x65;
    Deliver(nic, frame, length);

    EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 5);
    Deliver(nic, frame, ETHERNET_HEADER + 10);

    length = EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 6);
    Store16(ip + 2, IP_HEADER + ICMP_HEADER + PING_PAYLOAD - 1);
    ip[6] = 0x20; /* more fragments, in a length that isn't a multiple of 8 */
    REDO_IP_CHECKSUM();
    Deliver(nic, frame, length);

    length = EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 7);
    icmp[2] ^= 0xFF;
    Deliver(nic, frame, length);

    length = EchoFrame(nic, frame, ICMP_ECHO_REQUEST, TEST_NIC_PEER_ADDRESS, target, 8);
    ip[9] = IP_PROTOCOL_UNKNOWN;
    REDO_IP_CHECKSUM();
    Deliver(nic, frame, length);

    length = ArpFrame(frame, 1, BROADCAST_MAC, BROADCAST_MAC, target);
    frame[ETHERNET_HEADER + 4] = 8;
    Deliver(nic, frame, length);

#undef REDO_IP_CHECKSUM
}

static void BreakRing(TestNic *nic, uint32_t how)
{
    switch (how)
    {
    case TEST_NIC_BREAK_RX_HEAD:
        nic->rx_head += 4 * PACKET_RING_SLOTS;
        __atomic_store_n(Index(nic, PACKET_RING_RX_HEAD_OFFSET), nic->rx_head, __ATOMIC_RELEASE);
        nic->received_since_post++;
        break;

    case TEST_NIC_BREAK_OVERSIZE_SLOT:
        if (ReceiveRingHasRoom(nic))
        {
            NextReceiveFrame(nic, PACKET_RING_MAX_FRAME + 1);
            PublishReceived(nic);
        }
        break;

    case TEST_NIC_BREAK_BAD_POST:
    {
        const uint32_t kind = 0xBAD;

        sc_ChannelPost(nic->channel, &kind, sizeof(kind));
        break;
    }

    default:
        break;
    }
}

static void Serve(TestNic *nic)
{
    const TestNicRequest request = *(volatile TestNicRequest *)(nic->page + CHANNEL_REQUEST_OFFSET);
    int32_t result = 0;

    switch (request.kind)
    {
    case TEST_NIC_REQUEST_GENERATE:
        if ((request.length < PACKET_RING_MIN_FRAME + 4) || (request.length > PACKET_RING_MAX_FRAME))
        {
            result = -1;
            break;
        }

        nic->generate_remaining = request.count;
        nic->generate_length = request.length;
        nic->generate_sequence = 0;
        break;

    case TEST_NIC_REQUEST_COUNTERS:
        break;

    case TEST_NIC_REQUEST_BREAK_RING:
        BreakRing(nic, request.count);
        break;

    case TEST_NIC_REQUEST_SET_LINK:
        PostStatus(nic, request.count != 0);
        break;

    case TEST_NIC_REQUEST_PING:
    {
        uint8_t frame[64];

        if ((request.count == 0) || (request.count > TEST_NIC_MAX_PINGS))
        {
            result = -1;
            break;
        }

        nic->ping_target = request.address;
        nic->ping_count = request.count;
        nic->ping_pending = 1;
        Deliver(nic, frame, ArpFrame(frame, 1, BROADCAST_MAC, (const uint8_t *)"\0\0\0\0\0\0", request.address));
        break;
    }

    case TEST_NIC_REQUEST_DISCARD:
        nic->discard_remaining = request.count;
        break;

    case TEST_NIC_REQUEST_SEND_HOSTILE:
        SendHostile(nic, request.address);
        break;

    case TEST_NIC_REQUEST_SET_LEASE:
        if (request.count == 0)
        {
            result = -1;
            break;
        }

        nic->lease_seconds = request.count;
        break;

    case TEST_NIC_REQUEST_NAK:
        nic->naks_remaining = request.count;
        break;

    case TEST_NIC_REQUEST_FRAGMENT:
        nic->fragment_remaining = request.count;
        break;

    case TEST_NIC_REQUEST_REFUSE:
        nic->refuse_remaining = request.count;
        break;

    case TEST_NIC_REQUEST_REDIRECT:
        nic->redirect_remaining = request.count;
        break;

    case TEST_NIC_REQUEST_SEND_UDP:
    {
        const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};

        SendUdp(nic, NIC_MAC, request.address, TEST_NIC_ECHO_PORT, request.length, payload, sizeof(payload));
        break;
    }

    default:
        result = -1;
        break;
    }

    TestNicReply reply = nic->counters;

    reply.result = result;
    *(volatile TestNicReply *)(nic->page + CHANNEL_REPLY_OFFSET) = reply;
    sc_ChannelReply(nic->channel, sizeof(reply), 0);
}

int main(unsigned long arg)
{
    (void)arg;

    //  Static: GCC 13 zero-fills a stack struct this size with 16-byte stores at an 8-byte-aligned address, which
    //      fault under strict alignment.

    static TestNic nic;
    uint64_t page;
    uint64_t data_size;

    if ((sc_ChannelOpen(CHANNEL_NAME_TEST_NIC, &nic.channel, &page, &data_size) != CHANNEL_SUCCESS) ||
        (data_size < PACKET_RING_DATA_SIZE))
    {
        return 1;
    }

    nic.page = (uint8_t *)page;
    nic.lease_seconds = TEST_NIC_DEFAULT_LEASE;
    nic.data = nic.page + CHANNEL_DATA_OFFSET;
    nic.tx_tail = __atomic_load_n(Index(&nic, PACKET_RING_TX_TAIL_OFFSET), __ATOMIC_ACQUIRE);
    nic.rx_head = __atomic_load_n(Index(&nic, PACKET_RING_RX_HEAD_OFFSET), __ATOMIC_ACQUIRE);

    PostStatus(&nic, 1);

    for (;;)
    {
        HandleTransmitted(&nic);
        Generate(&nic);

        if (nic.received_since_post > 0)
        {
            const PacketRingReceivedPost received = {PACKET_RING_POST_RECEIVED};

            sc_ChannelPost(nic.channel, &received, sizeof(received));
            nic.received_since_post = 0;
        }

        const uint64_t timeout = (nic.generate_remaining > 0) ? GENERATE_POLL_US : CHANNEL_WAIT_FOREVER;
        const int received = sc_ChannelReceive(nic.channel, timeout, 0);

        if (received >= 0)
        {
            Serve(&nic);
        }
        else if ((received != CHANNEL_EVENT) && (received != CHANNEL_TIMED_OUT))
        {
            return 1;
        }
    }
}
