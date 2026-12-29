// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The test NIC: serves the test-nic channel's packet rings (packet_ring.h) with no device behind them.  It echoes the
//      kernel's test frames, plays the host 10.0.2.2 for its IPv4 stack -- with a DHCP server, a DNS server, a UDP
//      echo, and TCP echo and discard services -- and the same host and the link's router for its IPv6 stack, with a
//      DHCPv6 server.  On request it generates frames, pings the kernel, sends it malformed frames or breaks the ring
//      protocol, so `test net` can check the kernel's side of the rings and its stack, its recovery from a driver
//      killed mid-burst, and its handling of a hostile one.

#include "packet_ring.h"
#include "start_information.h"
#include "system_calls.h"

#define POLL_US             1000        /* while generating, or while a TCP timer runs */

#define ETHERNET_HEADER     14
#define ETHERTYPE_IPV4      0x0800
#define ETHERTYPE_ARP       0x0806
#define ETHERTYPE_IPV6      0x86DD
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
#define IP_PROTOCOL_TCP     6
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

#define TCP_HEADER          20
#define TCP_FIN             0x01
#define TCP_SYN             0x02
#define TCP_RST             0x04
#define TCP_PSH             0x08
#define TCP_ACK             0x10
#define TCP_MSS             1460
#define TCP_DEFAULT_MSS     536
#define TCP_RESEND_US       200000
#define TCP_MAX_RESENDS     50

#define IPV6_HEADER         40
#define IPV6_ADDRESS        16
#define IPV6_HOP_BY_HOP     0
#define IP_PROTOCOL_ICMPV6  58
#define ICMPV6_UNREACHABLE  1
#define ICMPV6_CODE_ADDRESS 3
#define ICMPV6_ECHO_REQUEST 128
#define ICMPV6_ECHO_REPLY   129
#define ICMPV6_MLD_REPORT   131
#define ICMPV6_MLD_DONE     132
#define ICMPV6_MLD2_REPORT  143
#define ICMPV6_ROUTER_SOLICITATION      133
#define ICMPV6_ROUTER_ADVERTISEMENT     134
#define ICMPV6_NEIGHBOUR_SOLICITATION   135
#define ICMPV6_NEIGHBOUR_ADVERTISEMENT  136
#define ND_HOP_LIMIT        255
#define ND_OPTION_SOURCE    1
#define ND_OPTION_TARGET    2
#define ND_OPTION_PREFIX    3
#define ND_OPTION_DNS       25      /* RFC 8106 */
#define ROUTER_LIFETIME     1800
#define PREFIX_VALID        86400
#define PREFIX_PREFERRED    14400

#define DHCPV6_CLIENT_PORT  546
#define DHCPV6_SERVER_PORT  547
#define DHCPV6_SOLICIT      1
#define DHCPV6_ADVERTISE    2
#define DHCPV6_REQUEST      3
#define DHCPV6_CONFIRM      4
#define DHCPV6_RENEW        5
#define DHCPV6_REBIND       6
#define DHCPV6_REPLY        7
#define DHCPV6_RELEASE      8
#define DHCPV6_DECLINE      9
#define DHCPV6_INFORMATION_REQUEST 11
#define DHCPV6_CLIENT_ID    1
#define DHCPV6_SERVER_ID    2
#define DHCPV6_IA_NA        3
#define DHCPV6_IA_ADDRESS   5
#define DHCPV6_PREFERENCE   7
#define DHCPV6_STATUS       13
#define DHCPV6_DNS_SERVERS  23
#define DHCPV6_MAX_DUID     130
#define DHCPV6_MAX_MESSAGE  512

//  Where the peer sends: the kernel's MAC, the family, and the two addresses, an IPv4 one in the first four bytes.

typedef struct IpPath
{
    uint8_t mac[PACKET_RING_MAC_LENGTH];
    uint32_t ipv6;
    uint8_t ours[IPV6_ADDRESS];
    uint8_t kernels[IPV6_ADDRESS];
} IpPath;

typedef enum TcpState
{
    TCP_FREE = 0,
    TCP_SYN_RECEIVED,
    TCP_ESTABLISHED,
    TCP_CLOSE_WAIT,             /* the kernel has finished: the FIN follows what is left to send */
} TcpState;

typedef struct TcpEnds
{
    IpPath path;
    uint32_t port;
    uint32_t service;                           /* ours */
} TcpEnds;

typedef struct TcpSegment
{
    uint32_t sequence;
    uint32_t acknowledgment;
    uint32_t flags;
    uint32_t window;
    const uint8_t *payload;
    uint32_t length;
} TcpSegment;

//  A connection the kernel opened.  'buffer' holds what an echo connection has yet to have acknowledged, from SND.UNA
//      on; SND.NXT goes back to SND.UNA when the timer runs out, and an ACK up to 'sent_max' moves it on again.

typedef struct TcpPeer
{
    TcpState state;
    TcpEnds ends;
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t sent_max;
    uint32_t rcv_nxt;
    uint32_t snd_wnd;
    uint32_t advertised;
    uint32_t mss;
    uint32_t resends;
    uint64_t resend_at;                         /* 0 while nothing waits for an ACK */
    uint32_t length;
    uint8_t buffer[TEST_NIC_TCP_WINDOW];
} TcpPeer;

typedef struct TestNic
{
    uint32_t channel;
    uint32_t client;                            /* the process attached to the rings; 0 while the kernel has them */
    uint32_t token;
    uint32_t link_up;
    uint32_t link_ups;
    uint32_t detached;                          /* the rings are a client's, gone or not attached yet: they stay idle */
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
    uint32_t tcp_drop_remaining;
    uint32_t tcp_initial_sequence;
    uint64_t tcp_zero_window_until;             /* 0 when the window isn't held closed */
    uint32_t tcp6_refuse_remaining;
    uint32_t advertise_flags;
    uint32_t ping6_pending;
    uint32_t ping6_count;
    uint8_t ping6_target[IPV6_ADDRESS];
    uint32_t lease6_seconds;
    TcpPeer tcp[TEST_NIC_TCP_CONNECTIONS];
    TestNicReply counters;
} TestNic;

//  The kernel's interface takes the NIC's address; the peer is the host at the far end of the wire.

static const uint8_t NIC_MAC[PACKET_RING_MAC_LENGTH] = {0x02, 0x54, 0x4E, 0x00, 0x00, 0x01};
static const uint8_t PEER_MAC[PACKET_RING_MAC_LENGTH] = {0x02, 0x54, 0x4E, 0x00, 0x00, 0x02};
static const uint8_t ROUTER_MAC[PACKET_RING_MAC_LENGTH] = {0x02, 0x54, 0x4E, 0x00, 0x00, 0x03};
static const uint8_t BROADCAST_MAC[PACKET_RING_MAC_LENGTH] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static const uint8_t ALL_NODES[IPV6_ADDRESS] = {0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01};
static const uint8_t UNSPECIFIED[IPV6_ADDRESS] = {0};
static const uint8_t SERVER_DUID[10] = {0x00, 0x03, 0x00, 0x01, 0x02, 0x54, 0x4E, 0x00, 0x00, 0x02};  /* DUID-LL of PEER_MAC */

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

static void Store64(uint8_t *at, uint64_t value)
{
    Store32(at, (uint32_t)(value >> 32));
    Store32(at + 4, (uint32_t)value);
}

static int Same(const uint8_t *first, const uint8_t *second, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++)
    {
        if (first[i] != second[i])
        {
            return 0;
        }
    }

    return 1;
}

static void Ipv6Address(uint8_t *at, uint64_t prefix, uint64_t identifier)
{
    Store64(at, prefix);
    Store64(at + 8, identifier);
}

static int InPrefix(const uint8_t *address, uint64_t prefix)
{
    uint8_t bytes[8];

    Store64(bytes, prefix);

    return Same(address, bytes, sizeof(bytes));
}

static int IsLinkLocal(const uint8_t *address)
{
    return (address[0] == 0xFE) && ((address[1] & 0xC0) == 0x80);
}

static int IsPeerIpv6(const uint8_t *address)
{
    uint8_t peer[IPV6_ADDRESS];

    Ipv6Address(peer, TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_PEER);

    if (Same(address, peer, IPV6_ADDRESS))
    {
        return 1;
    }

    Ipv6Address(peer, 0xFE80000000000000ULL, TEST_NIC_IPV6_PEER_LINK_LOCAL);

    return Same(address, peer, IPV6_ADDRESS);
}

//  The peer's address to send to 'destination' from: link-local to link-local, else its global one.

static void PeerSource(uint8_t *at, const uint8_t *destination)
{
    if (IsLinkLocal(destination) || (destination[0] == 0xFF))
    {
        Ipv6Address(at, 0xFE80000000000000ULL, TEST_NIC_IPV6_PEER_LINK_LOCAL);
    }
    else
    {
        Ipv6Address(at, TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_PEER);
    }
}

static void MulticastMac(uint8_t *mac, const uint8_t *address)
{
    mac[0] = 0x33;
    mac[1] = 0x33;
    Copy(mac + 2, address + 12, 4);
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

//  Over a UDP datagram or TCP segment that holds its own checksum, 0 when the checksum is right.

static uint32_t TransportChecksum(uint32_t protocol, uint32_t source, uint32_t destination, const uint8_t *transport, uint32_t length)
{
    uint8_t pseudo[12];

    Store32(pseudo, source);
    Store32(pseudo + 4, destination);
    pseudo[8] = 0;
    pseudo[9] = (uint8_t)protocol;
    Store16(pseudo + 10, length);

    return Fold(Sum(Sum(0, pseudo, sizeof(pseudo)), transport, length));
}

static uint32_t Ipv6Checksum(const uint8_t *source, const uint8_t *destination, uint32_t protocol, const uint8_t *data, uint32_t length)
{
    uint8_t pseudo[8];

    Store32(pseudo, length);
    Store32(pseudo + 4, protocol);

    return Fold(Sum(Sum(Sum(Sum(0, source, IPV6_ADDRESS), destination, IPV6_ADDRESS), pseudo, sizeof(pseudo)), data, length));
}

static void Ipv4Path(IpPath *path, const uint8_t *mac, uint32_t kernel)
{
    Zero((uint8_t *)path, sizeof(*path));
    Copy(path->mac, mac, PACKET_RING_MAC_LENGTH);
    Store32(path->ours, TEST_NIC_PEER_ADDRESS);
    Store32(path->kernels, kernel);
}

static void Ipv6Path(IpPath *path, const uint8_t *mac, const uint8_t *ours, const uint8_t *kernels)
{
    Copy(path->mac, mac, PACKET_RING_MAC_LENGTH);
    path->ipv6 = 1;
    Copy(path->ours, ours, IPV6_ADDRESS);
    Copy(path->kernels, kernels, IPV6_ADDRESS);
}

static int SamePath(const IpPath *first, const IpPath *second)
{
    return (first->ipv6 == second->ipv6) && Same(first->kernels, second->kernels, IPV6_ADDRESS) && Same(first->ours, second->ours, IPV6_ADDRESS);
}

static uint32_t IpHeaderLength(const IpPath *path)
{
    return path->ipv6 ? IPV6_HEADER : IP_HEADER;
}

static uint32_t PathChecksum(const IpPath *path, uint32_t protocol, const uint8_t *data, uint32_t length)
{
    return path->ipv6 ? Ipv6Checksum(path->ours, path->kernels, protocol, data, length)
                      : TransportChecksum(protocol, Load32(path->ours), Load32(path->kernels), data, length);
}

static uint64_t NowUs(void)
{
    uint64_t ticks;
    uint64_t frequency;

    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

    return (ticks / frequency) * 1000000 + ((ticks % frequency) * 1000000) / frequency;
}

static volatile uint32_t *Index(const TestNic *nic, uint32_t offset)
{
    return (volatile uint32_t *)(nic->data + offset);
}

static uint8_t *Slot(const TestNic *nic, uint32_t ring_offset, uint32_t count)
{
    return nic->data + ring_offset + (count & (PACKET_RING_SLOTS - 1)) * PACKET_RING_SLOT_SIZE;
}

static void PostToKernel(const TestNic *nic, uint32_t link_up)
{
    PacketRingStatusPost status = {PACKET_RING_POST_STATUS, link_up, PACKET_RING_MAX_FRAME - 14, {0}, {0}};

    Copy(status.mac, NIC_MAC, PACKET_RING_MAC_LENGTH);
    sc_ChannelPost(nic->channel, &status, sizeof(status));
}

static void ShowStatus(const TestNic *nic)
{
    volatile PacketRingStatus *status = (volatile PacketRingStatus *)(nic->data + PACKET_RING_STATUS_OFFSET);
    const uint32_t writing = status->sequence | 1;

    status->sequence = writing;
    __atomic_thread_fence(__ATOMIC_RELEASE);

    status->token = nic->token;
    status->link_up = nic->link_up;
    status->mtu = PACKET_RING_MAX_FRAME - 14;
    status->link_ups = nic->link_ups;

    for (uint32_t i = 0; i < PACKET_RING_MAC_LENGTH; i++)
    {
        status->mac[i] = NIC_MAC[i];
    }

    __atomic_store_n(&status->sequence, writing + 1, __ATOMIC_RELEASE);
}

//  Not 0 if the last driver had a client, which still has the rings.

static uint32_t ShownToken(const TestNic *nic)
{
    return ((const volatile PacketRingStatus *)(nic->data + PACKET_RING_STATUS_OFFSET))->token;
}

static void PostStatus(TestNic *nic, uint32_t link_up)
{
    nic->link_ups += (link_up && !nic->link_up) ? 1 : 0;
    nic->link_up = link_up;
    ShowStatus(nic);

    if (nic->client != 0)
    {
        sc_ChannelNotify(nic->channel, nic->client);
    }
    else if (!nic->detached)
    {
        PostToKernel(nic, link_up);
    }
}

//  The kernel's side is told that the link is down, so it leaves the rings alone.

static int32_t Attach(TestNic *nic, uint32_t client, uint32_t token)
{
    if ((token == 0) || (client == CHANNEL_KERNEL_CLIENT) || ((nic->client != 0) && (nic->client != client)))
    {
        return -1;
    }

    if ((nic->client == 0) && !nic->detached)
    {
        PostToKernel(nic, 0);
    }

    nic->client = client;
    nic->token = token;
    nic->detached = 0;
    nic->tx_tail = 0;
    nic->rx_head = 0;
    nic->received_since_post = 0;
    nic->generate_remaining = 0;

    for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
    {
        nic->tcp[i].state = TCP_FREE;
    }

    __atomic_store_n(Index(nic, PACKET_RING_TX_HEAD_OFFSET), 0, __ATOMIC_RELEASE);
    __atomic_store_n(Index(nic, PACKET_RING_TX_TAIL_OFFSET), 0, __ATOMIC_RELEASE);
    __atomic_store_n(Index(nic, PACKET_RING_RX_HEAD_OFFSET), 0, __ATOMIC_RELEASE);
    __atomic_store_n(Index(nic, PACKET_RING_RX_TAIL_OFFSET), 0, __ATOMIC_RELEASE);

    ShowStatus(nic);

    return 0;
}

//  The rings stay idle until another client attaches: only a driver that starts afresh goes back to the kernel's side.

static void ClientExited(TestNic *nic, uint32_t client)
{
    if ((client != 0) && (client == nic->client))
    {
        nic->client = 0;
        nic->token = 0;
        nic->detached = 1;
        ShowStatus(nic);
    }
}

#define PASSED_LAYOUT       2

typedef struct PassedState
{
    uint32_t layout;
    uint32_t client;
    uint32_t token;
    uint32_t link_up;
    uint32_t link_ups;
    uint32_t detached;
} PassedState;

static void HandOver(const TestNic *nic)
{
    const PassedState state = {PASSED_LAYOUT, nic->client, nic->token, nic->link_up, nic->link_ups, nic->detached};

    sc_DriverPassState(&state, sizeof(state));
    sc_DriverHandOver();
}

//  Without what the old driver passed on, the client finds token 0 and attaches again.

static void TakeState(TestNic *nic)
{
    PassedState state = {0};
    uint64_t length = 0;

    if ((sc_DriverTakeState(&state, sizeof(state), &length) == DRIVER_SUCCESS) && (length == sizeof(state)) && (state.layout == PASSED_LAYOUT) &&
        ((state.client == 0) == (state.token == 0)) && (state.link_up <= 1))
    {
        nic->client = state.client;
        nic->token = state.token;
        nic->link_up = state.link_up;
        nic->link_ups = state.link_ups;
        nic->detached = state.detached;
    }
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

static void Ipv6Header(uint8_t *ip, uint32_t next_header, uint32_t hop_limit, const uint8_t *source, const uint8_t *destination, uint32_t payload_length)
{
    Store32(ip, 0x60000000U);
    Store16(ip + 4, payload_length);
    ip[6] = (uint8_t)next_header;
    ip[7] = (uint8_t)hop_limit;
    Copy(ip + 8, source, IPV6_ADDRESS);
    Copy(ip + 24, destination, IPV6_ADDRESS);
}

//  The Ethernet and IP headers before the 'payload_length' bytes already at frame + ETHERNET_HEADER +
//      IpHeaderLength(path): the frame's length, padded to 60.

static uint32_t PathFrame(TestNic *nic, uint8_t *frame, const IpPath *path, uint32_t protocol, uint32_t payload_length)
{
    uint32_t length = ETHERNET_HEADER + IpHeaderLength(path) + payload_length;

    EthernetHeader(frame, path->mac, PEER_MAC, path->ipv6 ? ETHERTYPE_IPV6 : ETHERTYPE_IPV4);

    if (path->ipv6)
    {
        Ipv6Header(frame + ETHERNET_HEADER, protocol, 64, path->ours, path->kernels, payload_length);
    }
    else
    {
        IPHeader(nic, frame + ETHERNET_HEADER, protocol, Load32(path->ours), Load32(path->kernels), payload_length);
    }

    if (length < 60)
    {
        Zero(frame + length, 60 - length);
        length = 60;
    }

    return length;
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

//  A datagram from the peer to the kernel.  FRAGMENT splits only IPv4's.

static void SendUdp(TestNic *nic, const IpPath *path, uint32_t source_port, uint32_t destination_port, const uint8_t *payload,
                    uint32_t payload_length)
{
    uint8_t frame[PACKET_RING_MAX_FRAME];
    uint8_t *udp = frame + ETHERNET_HEADER + IpHeaderLength(path);
    const uint32_t udp_length = UDP_HEADER + payload_length;

    if (ETHERNET_HEADER + IpHeaderLength(path) + udp_length > PACKET_RING_MAX_FRAME)
    {
        return;
    }

    Store16(udp, source_port);
    Store16(udp + 2, destination_port);
    Store16(udp + 4, udp_length);
    Store16(udp + 6, 0);
    Copy(udp + UDP_HEADER, payload, payload_length);

    const uint32_t checksum = PathChecksum(path, IP_PROTOCOL_UDP, udp, udp_length);

    Store16(udp + 6, (checksum == 0) ? 0xFFFF : checksum);

    const uint32_t length = PathFrame(nic, frame, path, IP_PROTOCOL_UDP, udp_length);

    if (!path->ipv6 && (nic->fragment_remaining > 0) && (udp_length > 16))
    {
        const uint32_t first = (udp_length / 2) & ~7U;

        nic->fragment_remaining--;
        DeliverFragment(nic, frame, first, udp_length - first, 0);
        DeliverFragment(nic, frame, 0, first, 1);
        return;
    }

    Deliver(nic, frame, length);
}

static void SendUdp4(TestNic *nic, const uint8_t *destination_mac, uint32_t destination, uint32_t source_port, uint32_t destination_port,
                     const uint8_t *payload, uint32_t payload_length)
{
    IpPath path;

    Ipv4Path(&path, destination_mac, destination);
    SendUdp(nic, &path, source_port, destination_port, payload, payload_length);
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

    SendUdp4(nic, broadcast ? BROADCAST_MAC : message + 28, broadcast ? BROADCAST_ADDRESS : client_address, DHCP_SERVER_PORT,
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

//  An A or AAAA record for TEST_NIC_DNS_NAME, none for another type of it, and a name error for anything else.

static void Dns(TestNic *nic, const IpPath *path, uint32_t port, const uint8_t *query, uint32_t length)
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

    const uint32_t type = Load16(query + DNS_HEADER + name_length);
    const int answer = ours && ((type == 1) || (type == 28)) && (Load16(query + DNS_HEADER + name_length + 2) == 1);
    uint32_t size = question;

    Copy(response, query, question);
    Store16(response + 2, 0x8180 | (ours ? 0 : 3));     /* response, recursion desired and available; name error */
    Store16(response + 6, answer ? 1 : 0);
    Store16(response + 8, 0);
    Store16(response + 10, 0);

    if (answer)
    {
        uint8_t *record = response + question;

        Store16(record, 0xC000 | DNS_HEADER);           /* the question's name */
        Store16(record + 2, type);
        Store16(record + 4, 1);
        Store32(record + 6, TEST_NIC_DNS_TTL);

        if (type == 1)
        {
            Store16(record + 10, 4);
            Store32(record + 12, TEST_NIC_PEER_ADDRESS);
            size += 16;
        }
        else
        {
            Store16(record + 10, IPV6_ADDRESS);
            Ipv6Address(record + 12, TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_PEER);
            size += 12 + IPV6_ADDRESS;
        }
    }

    SendUdp(nic, path, DNS_PORT, port, response, size);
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
        ((Load16(udp + 6) != 0) && (TransportChecksum(IP_PROTOCOL_UDP, source, destination, udp, udp_length) != 0)))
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
        IpPath path;

        Ipv4Path(&path, frame + PACKET_RING_MAC_LENGTH, source);
        Dns(nic, &path, source_port, payload, payload_length);
    }
    else if ((destination == TEST_NIC_PEER_ADDRESS) && (destination_port == TEST_NIC_ECHO_PORT))
    {
        SendUdp4(nic, frame + PACKET_RING_MAC_LENGTH, source, TEST_NIC_ECHO_PORT, source_port, payload, payload_length);
        nic->counters.udp_echoed++;
    }
    else
    {
        nic->counters.frames_ignored++;
    }
}

//  TCP, as a small host: it takes data only in order, acknowledges every segment with data at once, and sends again
//      everything unacknowledged when its timer runs out.

static int SequenceBefore(uint32_t first, uint32_t second)
{
    return (int32_t)(first - second) < 0;
}

static void SendTcp(TestNic *nic, const TcpEnds *ends, const TcpSegment *segment)
{
    uint8_t frame[PACKET_RING_MAX_FRAME];
    uint8_t *tcp = frame + ETHERNET_HEADER + IpHeaderLength(&ends->path);
    const uint32_t header = TCP_HEADER + (((segment->flags & TCP_SYN) != 0) ? 4 : 0);
    const uint32_t tcp_length = header + segment->length;

    Store16(tcp, ends->service);
    Store16(tcp + 2, ends->port);
    Store32(tcp + 4, segment->sequence);
    Store32(tcp + 8, segment->acknowledgment);
    tcp[12] = (uint8_t)((header / 4) << 4);
    tcp[13] = (uint8_t)segment->flags;
    Store16(tcp + 14, segment->window);
    Store32(tcp + 16, 0);

    if ((segment->flags & TCP_SYN) != 0)
    {
        tcp[TCP_HEADER] = 2;
        tcp[TCP_HEADER + 1] = 4;
        Store16(tcp + TCP_HEADER + 2, TCP_MSS + IP_HEADER - IpHeaderLength(&ends->path));
    }

    Copy(tcp + header, segment->payload, segment->length);
    Store16(tcp + 16, PathChecksum(&ends->path, IP_PROTOCOL_TCP, tcp, tcp_length));
    Deliver(nic, frame, PathFrame(nic, frame, &ends->path, IP_PROTOCOL_TCP, tcp_length));
}

static uint32_t TcpWindow(const TestNic *nic, const TcpPeer *peer)
{
    if (nic->tcp_zero_window_until != 0)
    {
        return 0;
    }

    return (peer->ends.service == TEST_NIC_TCP_ECHO_PORT) ? TEST_NIC_TCP_WINDOW - peer->length : TEST_NIC_TCP_WINDOW;
}

static void SendFromPeer(TestNic *nic, TcpPeer *peer, uint32_t sequence, uint32_t flags, const uint8_t *payload, uint32_t length)
{
    const TcpSegment segment = {sequence, peer->rcv_nxt, flags, TcpWindow(nic, peer), payload, length};

    SendTcp(nic, &peer->ends, &segment);
    peer->advertised = segment.window;

    if (SequenceBefore(peer->sent_max, sequence + length))
    {
        peer->sent_max = sequence + length;
    }
}

static void ArmResend(TcpPeer *peer)
{
    if (peer->resend_at == 0)
    {
        peer->resend_at = NowUs() + TCP_RESEND_US;
    }
}

//  What the kernel's window lets go of an echo's data, then the FIN once the kernel has finished and everything else
//      has gone.

static void TcpTransmit(TestNic *nic, TcpPeer *peer)
{
    if (peer->state == TCP_SYN_RECEIVED)
    {
        return;
    }

    for (;;)
    {
        const uint32_t offset = peer->snd_nxt - peer->snd_una;

        if (offset >= peer->length)
        {
            break;
        }

        const uint32_t open = (peer->snd_wnd > offset) ? peer->snd_wnd - offset : 0;
        uint32_t take = peer->length - offset;

        take = (take < open) ? take : open;
        take = (take < peer->mss) ? take : peer->mss;

        if (take == 0)
        {
            ArmResend(peer);        /* to probe the closed window */
            return;
        }

        SendFromPeer(nic, peer, peer->snd_nxt, TCP_ACK | TCP_PSH, peer->buffer + offset, take);
        peer->snd_nxt += take;
        ArmResend(peer);
    }

    if ((peer->state == TCP_CLOSE_WAIT) && (peer->snd_nxt == peer->snd_una + peer->length))
    {
        SendFromPeer(nic, peer, peer->snd_nxt, TCP_ACK | TCP_FIN, 0, 0);
        peer->snd_nxt++;
        peer->sent_max = SequenceBefore(peer->sent_max, peer->snd_nxt) ? peer->snd_nxt : peer->sent_max;
        ArmResend(peer);
    }
}

//  Everything unacknowledged again: the SYN-ACK, or the data and the FIN; one byte into a window held closed.

static void TcpResend(TestNic *nic, TcpPeer *peer)
{
    peer->resend_at = 0;

    if (++peer->resends > TCP_MAX_RESENDS)
    {
        peer->state = TCP_FREE;
        return;
    }

    nic->counters.tcp_resent++;

    if (peer->state == TCP_SYN_RECEIVED)
    {
        SendFromPeer(nic, peer, peer->snd_una, TCP_SYN | TCP_ACK, 0, 0);
        ArmResend(peer);
        return;
    }

    peer->snd_nxt = peer->snd_una;

    if ((peer->snd_wnd == 0) && (peer->length > 0))
    {
        SendFromPeer(nic, peer, peer->snd_nxt, TCP_ACK, peer->buffer, 1);
        peer->snd_nxt++;
        ArmResend(peer);
        return;
    }

    TcpTransmit(nic, peer);
}

static uint32_t MssOption(const uint8_t *tcp, uint32_t header)
{
    for (uint32_t at = TCP_HEADER; at < header;)
    {
        if (tcp[at] == 0)
        {
            break;
        }

        if (tcp[at] == 1)
        {
            at++;
            continue;
        }

        if ((at + 1 >= header) || (tcp[at + 1] < 2) || (at + tcp[at + 1] > header))
        {
            break;
        }

        if ((tcp[at] == 2) && (tcp[at + 1] == 4))
        {
            const uint32_t mss = Load16(tcp + at + 2);

            return (mss < TCP_MSS) ? mss : TCP_MSS;
        }

        at += tcp[at + 1];
    }

    return TCP_DEFAULT_MSS;
}

static TcpPeer *FindPeer(TestNic *nic, const TcpEnds *ends)
{
    for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
    {
        TcpPeer *peer = &nic->tcp[i];

        if ((peer->state != TCP_FREE) && SamePath(&peer->ends.path, &ends->path) && (peer->ends.port == ends->port) &&
            (peer->ends.service == ends->service))
        {
            return peer;
        }
    }

    return 0;
}

//  A SYN to one of the services: a SYN-ACK, if a connection is free.

static void TcpAccept(TestNic *nic, const TcpEnds *ends, uint32_t sequence, uint32_t window, const uint8_t *tcp, uint32_t header)
{
    for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
    {
        TcpPeer *peer = &nic->tcp[i];

        if (peer->state != TCP_FREE)
        {
            continue;
        }

        nic->tcp_initial_sequence += 0x10000 + (uint32_t)NowUs();

        peer->state = TCP_SYN_RECEIVED;
        peer->ends = *ends;
        peer->snd_una = nic->tcp_initial_sequence;
        peer->snd_nxt = peer->snd_una + 1;
        peer->sent_max = peer->snd_nxt;
        peer->rcv_nxt = sequence + 1;
        peer->snd_wnd = window;
        peer->mss = MssOption(tcp, header);
        peer->resends = 0;
        peer->resend_at = 0;
        peer->length = 0;
        SendFromPeer(nic, peer, peer->snd_una, TCP_SYN | TCP_ACK, 0, 0);
        ArmResend(peer);
        return;
    }
}

//  RFC 9293 3.10.7.1: a segment for no connection is answered with a RST, unless it is one.

static void TcpRefuse(TestNic *nic, const TcpEnds *ends, uint32_t sequence, uint32_t acknowledgment, uint32_t flags, uint32_t length)
{
    TcpSegment reset = {acknowledgment, 0, TCP_RST, 0, 0, 0};

    if ((flags & TCP_ACK) == 0)
    {
        reset.sequence = 0;
        reset.acknowledgment = sequence + length + (((flags & TCP_SYN) != 0) ? 1 : 0) + (((flags & TCP_FIN) != 0) ? 1 : 0);
        reset.flags = TCP_RST | TCP_ACK;
    }

    SendTcp(nic, ends, &reset);
    nic->counters.tcp_resets_sent++;
}

static void TcpAcknowledged(TestNic *nic, TcpPeer *peer, uint32_t acknowledgment, uint32_t window)
{
    peer->snd_wnd = window;

    if (!SequenceBefore(peer->snd_una, acknowledgment) || SequenceBefore(peer->sent_max, acknowledgment))
    {
        return;
    }

    if (peer->state == TCP_SYN_RECEIVED)
    {
        if (acknowledgment != peer->snd_una + 1)
        {
            return;
        }

        peer->state = TCP_ESTABLISHED;
        peer->snd_una = acknowledgment;
        nic->counters.tcp_accepted++;
        nic->counters.tcp6_accepted += peer->ends.path.ipv6;
    }
    else if (acknowledgment - peer->snd_una > peer->length)
    {
        peer->state = TCP_FREE;         /* the FIN is acknowledged */
        nic->counters.tcp_finished++;
        return;
    }
    else
    {
        const uint32_t acknowledged = acknowledgment - peer->snd_una;

        for (uint32_t i = acknowledged; i < peer->length; i++)
        {
            peer->buffer[i - acknowledged] = peer->buffer[i];
        }

        peer->length -= acknowledged;
        peer->snd_una = acknowledgment;
    }

    peer->snd_nxt = SequenceBefore(peer->snd_nxt, acknowledgment) ? acknowledgment : peer->snd_nxt;
    peer->resends = 0;
    peer->resend_at = 0;

    if (peer->snd_nxt != peer->snd_una)
    {
        ArmResend(peer);
    }
}

//  Data at RCV.NXT, as much as the window takes, and a FIN that follows all of it.  Anything with data, or a FIN, is
//      acknowledged, by what is sent next if that goes at once.

static void TcpReceive(TestNic *nic, TcpPeer *peer, uint32_t sequence, uint32_t flags, const uint8_t *data, uint32_t length)
{
    const uint32_t sent = peer->sent_max;
    const uint32_t was_advertised = peer->advertised;
    int answer = (length > 0) || ((flags & TCP_FIN) != 0);

    if (peer->state == TCP_SYN_RECEIVED)
    {
        return;
    }

    if ((length > 0) && (nic->tcp_drop_remaining > 0))
    {
        nic->tcp_drop_remaining--;
        nic->counters.tcp_dropped++;
        return;
    }

    if ((length > 0) && SequenceBefore(sequence, peer->rcv_nxt) && SequenceBefore(peer->rcv_nxt, sequence + length))
    {
        const uint32_t seen = peer->rcv_nxt - sequence;

        data += seen;
        length -= seen;
        sequence = peer->rcv_nxt;
    }

    if ((length > 0) && SequenceBefore(peer->rcv_nxt, sequence))
    {
        nic->counters.tcp_out_of_order++;
    }
    else if ((length > 0) && (sequence == peer->rcv_nxt) && (peer->state == TCP_ESTABLISHED))
    {
        const uint32_t room = TcpWindow(nic, peer);
        const uint32_t taken = (length < room) ? length : room;

        if (peer->ends.service == TEST_NIC_TCP_ECHO_PORT)
        {
            Copy(peer->buffer + peer->length, data, taken);
            peer->length += taken;
        }

        peer->rcv_nxt += taken;
        nic->counters.tcp_bytes_received += taken;
        flags &= (taken == length) ? 0xFF : ~(uint32_t)TCP_FIN;
    }

    if (((flags & TCP_FIN) != 0) && (sequence + length == peer->rcv_nxt) && (peer->state == TCP_ESTABLISHED))
    {
        peer->rcv_nxt++;
        peer->state = TCP_CLOSE_WAIT;
    }

    TcpTransmit(nic, peer);

    //  Nothing went to carry the ACK owed, or the window has opened from under a segment.

    answer = answer || ((was_advertised < peer->mss) && (TcpWindow(nic, peer) >= peer->mss));

    if (answer && (peer->sent_max == sent) && (peer->advertised == was_advertised))
    {
        SendFromPeer(nic, peer, peer->snd_nxt, TCP_ACK, 0, 0);
    }
}

//  A segment that came on 'path', its checksum right.

static void HandleTcpSegment(TestNic *nic, const IpPath *path, const uint8_t *tcp, uint32_t tcp_length)
{
    const uint32_t header = (uint32_t)(tcp[12] >> 4) * 4;

    if ((header < TCP_HEADER) || (header > tcp_length))
    {
        nic->counters.frames_ignored++;
        return;
    }

    TcpEnds ends;

    ends.path = *path;
    ends.port = Load16(tcp);
    ends.service = Load16(tcp + 2);

    const uint32_t sequence = Load32(tcp + 4);
    const uint32_t acknowledgment = Load32(tcp + 8);
    const uint32_t flags = tcp[13];
    const uint32_t window = Load16(tcp + 14);
    TcpPeer *peer = FindPeer(nic, &ends);

    if ((flags & TCP_RST) != 0)
    {
        if (peer != 0)
        {
            peer->state = TCP_FREE;
        }
        return;
    }

    if (peer == 0)
    {
        const int served = ((flags & (TCP_SYN | TCP_ACK)) == TCP_SYN) &&
                           ((ends.service == TEST_NIC_TCP_ECHO_PORT) || (ends.service == TEST_NIC_TCP_DISCARD_PORT));

        if (served && path->ipv6 && (nic->tcp6_refuse_remaining > 0))
        {
            nic->tcp6_refuse_remaining--;
            TcpRefuse(nic, &ends, sequence, acknowledgment, flags, tcp_length - header);
        }
        else if (served)
        {
            TcpAccept(nic, &ends, sequence, window, tcp, header);
        }
        else
        {
            TcpRefuse(nic, &ends, sequence, acknowledgment, flags, tcp_length - header);
        }
        return;
    }

    if ((flags & TCP_SYN) != 0)
    {
        if ((peer->state == TCP_SYN_RECEIVED) && (sequence + 1 == peer->rcv_nxt))
        {
            SendFromPeer(nic, peer, peer->snd_una, TCP_SYN | TCP_ACK, 0, 0);
        }
        return;
    }

    if ((flags & TCP_ACK) == 0)
    {
        nic->counters.frames_ignored++;
        return;
    }

    TcpAcknowledged(nic, peer, acknowledgment, window);

    if (peer->state != TCP_FREE)
    {
        TcpReceive(nic, peer, sequence, flags, tcp + header, tcp_length - header);
    }
}

static void HandleTcp(TestNic *nic, const uint8_t *frame, uint32_t total, uint32_t source, uint32_t destination)
{
    const uint8_t *tcp = frame + ETHERNET_HEADER + IP_HEADER;
    const uint32_t tcp_length = total - IP_HEADER;
    IpPath path;

    if ((destination != TEST_NIC_PEER_ADDRESS) || (tcp_length < TCP_HEADER) ||
        (TransportChecksum(IP_PROTOCOL_TCP, source, destination, tcp, tcp_length) != 0))
    {
        nic->counters.frames_ignored++;
        return;
    }

    Ipv4Path(&path, frame + PACKET_RING_MAC_LENGTH, source);
    HandleTcpSegment(nic, &path, tcp, tcp_length);
}

//  Resets each connection, at the sequence number the kernel expects next if everything it was sent arrived.

static void TcpResetAll(TestNic *nic)
{
    for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
    {
        TcpPeer *peer = &nic->tcp[i];

        if (peer->state != TCP_FREE)
        {
            const TcpSegment reset = {peer->sent_max, 0, TCP_RST, 0, 0, 0};

            SendTcp(nic, &peer->ends, &reset);
            peer->state = TCP_FREE;
            nic->counters.tcp_resets_sent++;
        }
    }
}

//  The window held closed for 'ms', each connection told at once.

static void TcpCloseWindow(TestNic *nic, uint32_t ms)
{
    nic->tcp_zero_window_until = NowUs() + (uint64_t)ms * 1000;

    for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
    {
        TcpPeer *peer = &nic->tcp[i];

        if ((peer->state == TCP_ESTABLISHED) || (peer->state == TCP_CLOSE_WAIT))
        {
            SendFromPeer(nic, peer, peer->snd_nxt, TCP_ACK, 0, 0);
        }
    }
}

static void TcpTimers(TestNic *nic)
{
    const uint64_t now = NowUs();

    if ((nic->tcp_zero_window_until != 0) && (now >= nic->tcp_zero_window_until))
    {
        nic->tcp_zero_window_until = 0;

        for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
        {
            TcpPeer *peer = &nic->tcp[i];

            if ((peer->state == TCP_ESTABLISHED) || (peer->state == TCP_CLOSE_WAIT))
            {
                SendFromPeer(nic, peer, peer->snd_nxt, TCP_ACK, 0, 0);
            }
        }
    }

    for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
    {
        TcpPeer *peer = &nic->tcp[i];

        if ((peer->state != TCP_FREE) && (peer->resend_at != 0) && (now >= peer->resend_at))
        {
            TcpResend(nic, peer);
        }
    }
}

static int TcpTimerRunning(const TestNic *nic)
{
    int running = (nic->tcp_zero_window_until != 0);

    for (uint32_t i = 0; i < TEST_NIC_TCP_CONNECTIONS; i++)
    {
        running = running || ((nic->tcp[i].state != TCP_FREE) && (nic->tcp[i].resend_at != 0));
    }

    return running;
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

    case IP_PROTOCOL_TCP:
        HandleTcp(nic, frame, total, source, destination);
        break;

    default:
        nic->counters.frames_ignored++;
        break;
    }
}

//  IPv6.  ICMPv6 from the peer: the message is already at frame + ETHERNET_HEADER + IPV6_HEADER, its checksum not yet
//      filled in.

static void SendIcmpv6(TestNic *nic, uint8_t *frame, const uint8_t *mac, const uint8_t *source, const uint8_t *destination, uint32_t hop_limit,
                       uint32_t icmp_length)
{
    uint8_t *icmp = frame + ETHERNET_HEADER + IPV6_HEADER;

    Store16(icmp + 2, 0);
    Store16(icmp + 2, Ipv6Checksum(source, destination, IP_PROTOCOL_ICMPV6, icmp, icmp_length));
    EthernetHeader(frame, mac, PEER_MAC, ETHERTYPE_IPV6);
    Ipv6Header(frame + ETHERNET_HEADER, IP_PROTOCOL_ICMPV6, hop_limit, source, destination, icmp_length);
    Deliver(nic, frame, ETHERNET_HEADER + IPV6_HEADER + icmp_length);
}

//  To every node: the prefix, with A unless NO_SLAAC, the peer as DNS server, and the M and O flags asked for.

static void SendAdvertisement(TestNic *nic)
{
    uint8_t frame[160];
    uint8_t *icmp = frame + ETHERNET_HEADER + IPV6_HEADER;
    uint8_t *option = icmp + 16;
    uint8_t source[IPV6_ADDRESS];
    uint8_t mac[PACKET_RING_MAC_LENGTH];

    Zero(icmp, 80);
    icmp[0] = ICMPV6_ROUTER_ADVERTISEMENT;
    icmp[4] = 64;
    icmp[5] = (uint8_t)((((nic->advertise_flags & TEST_NIC_ADVERTISE_MANAGED) != 0) ? 0x80 : 0) |
                        (((nic->advertise_flags & TEST_NIC_ADVERTISE_OTHER) != 0) ? 0x40 : 0));
    Store16(icmp + 6, ROUTER_LIFETIME);

    option[0] = ND_OPTION_SOURCE;
    option[1] = 1;
    Copy(option + 2, PEER_MAC, PACKET_RING_MAC_LENGTH);
    option += 8;

    option[0] = ND_OPTION_PREFIX;
    option[1] = 4;
    option[2] = 64;
    option[3] = (uint8_t)(0x80 | (((nic->advertise_flags & TEST_NIC_ADVERTISE_NO_SLAAC) != 0) ? 0 : 0x40));
    Store32(option + 4, PREFIX_VALID);
    Store32(option + 8, PREFIX_PREFERRED);
    Store64(option + 16, TEST_NIC_IPV6_PREFIX);
    option += 32;

    option[0] = ND_OPTION_DNS;
    option[1] = 3;
    Store32(option + 4, ROUTER_LIFETIME);
    Ipv6Address(option + 8, TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_PEER);

    PeerSource(source, ALL_NODES);
    MulticastMac(mac, ALL_NODES);
    SendIcmpv6(nic, frame, mac, source, ALL_NODES, ND_HOP_LIMIT, 80);
    nic->counters.router_advertisements++;
}

//  For a solicitation of the peer's 'target': to its sender, or to every node for one checking its own address.

static void SendNeighbourAdvertisement(TestNic *nic, const uint8_t *mac, const uint8_t *destination, const uint8_t *target)
{
    uint8_t frame[128];
    uint8_t *icmp = frame + ETHERNET_HEADER + IPV6_HEADER;
    uint8_t all_nodes_mac[PACKET_RING_MAC_LENGTH];
    const int checking = Same(destination, UNSPECIFIED, IPV6_ADDRESS);

    Zero(icmp, 32);
    icmp[0] = ICMPV6_NEIGHBOUR_ADVERTISEMENT;
    icmp[4] = checking ? 0xA0 : 0xE0;           /* router, solicited unless it was a check, override */
    Copy(icmp + 8, target, IPV6_ADDRESS);
    icmp[24] = ND_OPTION_TARGET;
    icmp[25] = 1;
    Copy(icmp + 26, PEER_MAC, PACKET_RING_MAC_LENGTH);

    MulticastMac(all_nodes_mac, ALL_NODES);
    SendIcmpv6(nic, frame, checking ? all_nodes_mac : mac, target, checking ? ALL_NODES : destination, ND_HOP_LIMIT, 32);
    nic->counters.neighbour_advertisements++;
}

static void SendNeighbourSolicitation(TestNic *nic, const uint8_t *target)
{
    uint8_t frame[128];
    uint8_t *icmp = frame + ETHERNET_HEADER + IPV6_HEADER;
    uint8_t group[IPV6_ADDRESS] = {0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0xFF, 0, 0, 0};
    uint8_t source[IPV6_ADDRESS];
    uint8_t mac[PACKET_RING_MAC_LENGTH];

    Copy(group + 13, target + 13, 3);
    Zero(icmp, 32);
    icmp[0] = ICMPV6_NEIGHBOUR_SOLICITATION;
    Copy(icmp + 8, target, IPV6_ADDRESS);
    icmp[24] = ND_OPTION_SOURCE;
    icmp[25] = 1;
    Copy(icmp + 26, PEER_MAC, PACKET_RING_MAC_LENGTH);

    PeerSource(source, target);
    MulticastMac(mac, group);
    SendIcmpv6(nic, frame, mac, source, group, ND_HOP_LIMIT, 32);
}

static void SendPings6(TestNic *nic)
{
    uint8_t frame[160];
    uint8_t *icmp = frame + ETHERNET_HEADER + IPV6_HEADER;
    uint8_t source[IPV6_ADDRESS];

    PeerSource(source, nic->ping6_target);

    for (uint32_t sequence = 1; sequence <= nic->ping6_count; sequence++)
    {
        icmp[0] = ICMPV6_ECHO_REQUEST;
        icmp[1] = 0;
        Store16(icmp + 4, TEST_NIC_PING_IDENTIFIER);
        Store16(icmp + 6, sequence);

        for (uint32_t i = 0; i < PING_PAYLOAD; i++)
        {
            icmp[ICMP_HEADER + i] = (uint8_t)(0x40 + i);
        }

        SendIcmpv6(nic, frame, NIC_MAC, source, nic->ping6_target, 64, ICMP_HEADER + PING_PAYLOAD);
    }

    nic->ping6_pending = 0;
}

//  An echo request the kernel sent: answered as the host it was for, or with address unreachable from the router.

static void AnswerEcho6(TestNic *nic, const uint8_t *frame, const uint8_t *source, const uint8_t *destination, const uint8_t *request,
                        uint32_t length)
{
    uint8_t answer[PACKET_RING_MAX_FRAME];
    uint8_t *icmp = answer + ETHERNET_HEADER + IPV6_HEADER;
    uint8_t from[IPV6_ADDRESS];

    if (InPrefix(destination, TEST_NIC_IPV6_UNREACHABLE_PREFIX))
    {
        const uint32_t quoted = IPV6_HEADER + length;

        Zero(icmp, ICMP_HEADER);
        icmp[0] = ICMPV6_UNREACHABLE;
        icmp[1] = ICMPV6_CODE_ADDRESS;
        Copy(icmp + ICMP_HEADER, frame + ETHERNET_HEADER, quoted);
        PeerSource(from, source);
        SendIcmpv6(nic, answer, frame + PACKET_RING_MAC_LENGTH, from, source, 64, ICMP_HEADER + quoted);
        nic->counters.echoes6_answered++;
        return;
    }

    if (!IsPeerIpv6(destination) && (IsLinkLocal(destination) || InPrefix(destination, TEST_NIC_IPV6_PREFIX)))
    {
        nic->counters.frames_ignored++;
        return;
    }

    Copy(icmp, request, length);
    icmp[0] = ICMPV6_ECHO_REPLY;
    SendIcmpv6(nic, answer, frame + PACKET_RING_MAC_LENGTH, destination, source, 64, length);
    nic->counters.echoes6_answered++;
}

static void HandleIcmpv6(TestNic *nic, const uint8_t *frame, const uint8_t *source, const uint8_t *destination, uint32_t hop_limit,
                         const uint8_t *icmp, uint32_t length)
{
    if ((length < ICMP_HEADER) || (Ipv6Checksum(source, destination, IP_PROTOCOL_ICMPV6, icmp, length) != 0))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const int discovery = (hop_limit == ND_HOP_LIMIT) && (icmp[1] == 0);

    if (icmp[0] == ICMPV6_ECHO_REQUEST)
    {
        AnswerEcho6(nic, frame, source, destination, icmp, length);
    }
    else if ((icmp[0] == ICMPV6_ECHO_REPLY) && (Load16(icmp + 4) == TEST_NIC_PING_IDENTIFIER) && Same(source, nic->ping6_target, IPV6_ADDRESS))
    {
        nic->counters.ping6_replies++;
    }
    else if ((icmp[0] == ICMPV6_ROUTER_SOLICITATION) && discovery)
    {
        nic->counters.router_solicitations++;
        SendAdvertisement(nic);
    }
    else if ((icmp[0] == ICMPV6_NEIGHBOUR_SOLICITATION) && discovery && (length >= 24) && IsPeerIpv6(icmp + 8))
    {
        SendNeighbourAdvertisement(nic, frame + PACKET_RING_MAC_LENGTH, source, icmp + 8);
    }
    else if ((icmp[0] == ICMPV6_NEIGHBOUR_ADVERTISEMENT) && discovery && (length >= 24) && nic->ping6_pending &&
             Same(icmp + 8, nic->ping6_target, IPV6_ADDRESS))
    {
        SendPings6(nic);
    }
    else if ((icmp[0] == ICMPV6_MLD2_REPORT) || (icmp[0] == ICMPV6_MLD_REPORT) || (icmp[0] == ICMPV6_MLD_DONE))
    {
        nic->counters.mld_reports++;
    }
    else
    {
        nic->counters.frames_ignored++;
    }
}

static uint32_t PutOption6(uint8_t *at, uint32_t code, const uint8_t *data, uint32_t length)
{
    Store16(at, code);
    Store16(at + 2, length);
    Copy(at + 4, data, length);

    return 4 + length;
}

//  The one lease: ADVERTISE for a SOLICIT, a REPLY with it to REQUEST, RENEW and REBIND, and a plain REPLY to the rest.

static void Dhcpv6(TestNic *nic, const IpPath *path, const uint8_t *message, uint32_t length)
{
    const uint8_t *client = 0;
    uint32_t client_length = 0;
    const uint8_t *server = 0;
    uint32_t server_length = 0;
    uint32_t iaid = 0;
    int asks_address = 0;

    for (uint32_t at = 4; at + 4 <= length;)
    {
        const uint32_t code = Load16(message + at);
        const uint32_t option_length = Load16(message + at + 2);

        if (at + 4 + option_length > length)
        {
            nic->counters.frames_ignored++;
            return;
        }

        if (code == DHCPV6_CLIENT_ID)
        {
            client = message + at + 4;
            client_length = option_length;
        }
        else if (code == DHCPV6_SERVER_ID)
        {
            server = message + at + 4;
            server_length = option_length;
        }
        else if ((code == DHCPV6_IA_NA) && (option_length >= 12))
        {
            iaid = Load32(message + at + 4);
            asks_address = 1;
        }

        at += 4 + option_length;
    }

    if ((length < 4) || (client == 0) || (client_length > DHCPV6_MAX_DUID) ||
        ((server != 0) && ((server_length != sizeof(SERVER_DUID)) || !Same(server, SERVER_DUID, sizeof(SERVER_DUID)))))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint32_t type = message[0];
    int lease = 0;
    int status = 0;

    switch (type)
    {
    case DHCPV6_SOLICIT:
    case DHCPV6_REQUEST:
        lease = asks_address;
        break;

    case DHCPV6_RENEW:
    case DHCPV6_REBIND:
        lease = asks_address;
        nic->counters.dhcpv6_renewals++;
        break;

    case DHCPV6_RELEASE:
        nic->counters.dhcpv6_releases++;
        status = 1;
        break;

    case DHCPV6_CONFIRM:
    case DHCPV6_DECLINE:
        status = 1;
        break;

    case DHCPV6_INFORMATION_REQUEST:
        nic->counters.dhcpv6_informations++;
        break;

    default:
        nic->counters.frames_ignored++;
        return;
    }

    uint8_t reply[DHCPV6_MAX_MESSAGE];
    uint8_t field[40];
    uint32_t at = 4;

    reply[0] = (type == DHCPV6_SOLICIT) ? DHCPV6_ADVERTISE : DHCPV6_REPLY;
    Copy(reply + 1, message + 1, 3);
    at += PutOption6(reply + at, DHCPV6_CLIENT_ID, client, client_length);
    at += PutOption6(reply + at, DHCPV6_SERVER_ID, SERVER_DUID, sizeof(SERVER_DUID));

    if (lease)
    {
        Store32(field, iaid);
        Store32(field + 4, nic->lease6_seconds / 2);
        Store32(field + 8, nic->lease6_seconds / 5 * 4);
        Store16(field + 12, DHCPV6_IA_ADDRESS);
        Store16(field + 14, 24);
        Ipv6Address(field + 16, TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_LEASE);
        Store32(field + 32, nic->lease6_seconds);
        Store32(field + 36, nic->lease6_seconds);
        at += PutOption6(reply + at, DHCPV6_IA_NA, field, 40);
    }

    if (type == DHCPV6_SOLICIT)
    {
        field[0] = 255;
        at += PutOption6(reply + at, DHCPV6_PREFERENCE, field, 1);
    }

    if (status)
    {
        Store16(field, 0);
        at += PutOption6(reply + at, DHCPV6_STATUS, field, 2);
    }
    else
    {
        Ipv6Address(field, TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_PEER);
        at += PutOption6(reply + at, DHCPV6_DNS_SERVERS, field, IPV6_ADDRESS);
    }

    SendUdp(nic, path, DHCPV6_SERVER_PORT, DHCPV6_CLIENT_PORT, reply, at);

    if (type == DHCPV6_SOLICIT)
    {
        nic->counters.dhcpv6_advertises++;
    }
    else
    {
        nic->counters.dhcpv6_replies++;
    }
}

static void HandleUdp6(TestNic *nic, const uint8_t *frame, const uint8_t *source, const uint8_t *destination, const uint8_t *udp,
                       uint32_t length)
{
    const uint32_t udp_length = (length >= UDP_HEADER) ? Load16(udp + 4) : 0;

    if ((udp_length < UDP_HEADER) || (udp_length > length) || (Ipv6Checksum(source, destination, IP_PROTOCOL_UDP, udp, udp_length) != 0))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint32_t source_port = Load16(udp);
    const uint32_t destination_port = Load16(udp + 2);
    const uint8_t *payload = udp + UDP_HEADER;
    const uint32_t payload_length = udp_length - UDP_HEADER;
    uint8_t ours[IPV6_ADDRESS];
    IpPath path;

    PeerSource(ours, source);
    Ipv6Path(&path, frame + PACKET_RING_MAC_LENGTH, IsPeerIpv6(destination) ? destination : ours, source);

    if ((destination_port == DHCPV6_SERVER_PORT) && (source_port == DHCPV6_CLIENT_PORT))
    {
        Dhcpv6(nic, &path, payload, payload_length);
    }
    else if (IsPeerIpv6(destination) && (destination_port == DNS_PORT))
    {
        Dns(nic, &path, source_port, payload, payload_length);
    }
    else if (IsPeerIpv6(destination) && (destination_port == TEST_NIC_ECHO_PORT))
    {
        SendUdp(nic, &path, TEST_NIC_ECHO_PORT, source_port, payload, payload_length);
        nic->counters.udp6_echoed++;
    }
    else
    {
        nic->counters.frames_ignored++;
    }
}

static void HandleTcp6(TestNic *nic, const uint8_t *frame, const uint8_t *source, const uint8_t *destination, const uint8_t *tcp,
                       uint32_t length)
{
    IpPath path;

    if (!IsPeerIpv6(destination) || (length < TCP_HEADER) || (Ipv6Checksum(source, destination, IP_PROTOCOL_TCP, tcp, length) != 0))
    {
        nic->counters.frames_ignored++;
        return;
    }

    Ipv6Path(&path, frame + PACKET_RING_MAC_LENGTH, destination, source);
    HandleTcpSegment(nic, &path, tcp, length);
}

//  One hop-by-hop header is skipped, as MLD's reports carry one.

static void HandleIPv6(TestNic *nic, const uint8_t *frame, uint32_t length)
{
    const uint8_t *ip = frame + ETHERNET_HEADER;

    if ((length < ETHERNET_HEADER + IPV6_HEADER) || ((ip[0] >> 4) != 6) || (Load16(ip + 4) > length - ETHERNET_HEADER - IPV6_HEADER))
    {
        nic->counters.frames_ignored++;
        return;
    }

    const uint8_t *source = ip + 8;
    const uint8_t *destination = ip + 24;
    uint32_t next_header = ip[6];
    uint32_t offset = IPV6_HEADER;
    uint32_t end = IPV6_HEADER + Load16(ip + 4);

    if (next_header == IPV6_HOP_BY_HOP)
    {
        if (offset + 8 > end)
        {
            nic->counters.frames_ignored++;
            return;
        }

        next_header = ip[offset];
        offset += 8 * (ip[offset + 1] + 1);
    }

    if (offset > end)
    {
        nic->counters.frames_ignored++;
        return;
    }

    switch (next_header)
    {
    case IP_PROTOCOL_ICMPV6:
        HandleIcmpv6(nic, frame, source, destination, ip[7], ip + offset, end - offset);
        break;

    case IP_PROTOCOL_UDP:
        HandleUdp6(nic, frame, source, destination, ip + offset, end - offset);
        break;

    case IP_PROTOCOL_TCP:
        HandleTcp6(nic, frame, source, destination, ip + offset, end - offset);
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

    if (nic->detached || (head - nic->tx_tail > PACKET_RING_SLOTS))
    {
        return;
    }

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

            case ETHERTYPE_IPV6:
                HandleIPv6(nic, frame, length);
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

static void Serve(TestNic *nic, uint32_t client, uint32_t length)
{
    if ((length == sizeof(PacketRingAttachRequest)) &&
        (*(volatile uint32_t *)(nic->page + CHANNEL_REQUEST_OFFSET) == PACKET_RING_REQUEST_ATTACH))
    {
        const PacketRingAttachRequest attach = *(volatile PacketRingAttachRequest *)(nic->page + CHANNEL_REQUEST_OFFSET);

        ((volatile PacketRingAttachReply *)(nic->page + CHANNEL_REPLY_OFFSET))->result = Attach(nic, client, attach.token);
        sc_ChannelReply(nic->channel, sizeof(PacketRingAttachReply), 0);
        return;
    }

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

    case TEST_NIC_REQUEST_TCP_DROP:
        nic->tcp_drop_remaining = request.count;
        break;

    case TEST_NIC_REQUEST_TCP_ZERO_WINDOW:
        if (request.count == 0)
        {
            result = -1;
            break;
        }

        TcpCloseWindow(nic, request.count);
        break;

    case TEST_NIC_REQUEST_TCP_RESET:
        TcpResetAll(nic);
        break;

    case TEST_NIC_REQUEST_ADVERTISE:
        nic->advertise_flags = request.count;
        SendAdvertisement(nic);
        break;

    case TEST_NIC_REQUEST_PING6:
        if ((request.count == 0) || (request.count > TEST_NIC_MAX_PINGS))
        {
            result = -1;
            break;
        }

        Copy(nic->ping6_target, request.address6, IPV6_ADDRESS);
        nic->ping6_count = request.count;
        nic->ping6_pending = 1;
        SendNeighbourSolicitation(nic, nic->ping6_target);
        break;

    case TEST_NIC_REQUEST_SET_LEASE6:
        if (request.count == 0)
        {
            result = -1;
            break;
        }

        nic->lease6_seconds = request.count;
        break;

    case TEST_NIC_REQUEST_TCP6_REFUSE:
        nic->tcp6_refuse_remaining = request.count;
        break;

    case TEST_NIC_REQUEST_SEND_UDP:
    {
        const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};

        SendUdp4(nic, NIC_MAC, request.address, TEST_NIC_ECHO_PORT, request.length, payload, sizeof(payload));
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

    //  After the reply, as the kernel may kill the driver for it at once.

    if (request.kind == TEST_NIC_REQUEST_BREAK_RING)
    {
        BreakRing(nic, request.count);
    }
}

int main(const StartInformation *start)
{
    (void)start;

    //  Static: GCC 13 zero-fills a stack struct this size with 16-byte stores at an 8-byte-aligned address, which
    //      fault under strict alignment.

    static TestNic nic;
    uint64_t page;
    uint64_t data_size;

    if (sc_DriverTakeOver() != DRIVER_SUCCESS)
    {
        return 1;
    }

    if ((sc_ChannelOpen(CHANNEL_NAME_TEST_NIC, &nic.channel, &page, &data_size) != CHANNEL_SUCCESS) ||
        (data_size < PACKET_RING_DATA_SIZE))
    {
        return 1;
    }

    nic.page = (uint8_t *)page;
    nic.lease_seconds = TEST_NIC_DEFAULT_LEASE;
    nic.lease6_seconds = TEST_NIC_DEFAULT_LEASE6;
    nic.data = nic.page + CHANNEL_DATA_OFFSET;
    nic.tx_tail = __atomic_load_n(Index(&nic, PACKET_RING_TX_TAIL_OFFSET), __ATOMIC_ACQUIRE);
    nic.rx_head = __atomic_load_n(Index(&nic, PACKET_RING_RX_HEAD_OFFSET), __ATOMIC_ACQUIRE);

    nic.link_up = 1;
    nic.link_ups = 1;
    TakeState(&nic);

    if ((nic.client == 0) && (ShownToken(&nic) != 0))
    {
        nic.detached = 1;
    }

    PostStatus(&nic, nic.link_up);

    for (;;)
    {
        HandleTransmitted(&nic);
        Generate(&nic);
        TcpTimers(&nic);

        if (nic.received_since_post > 0)
        {
            const PacketRingReceivedPost received = {PACKET_RING_POST_RECEIVED};

            if (nic.client != 0)
            {
                sc_ChannelNotify(nic.channel, nic.client);
            }
            else
            {
                sc_ChannelPost(nic.channel, &received, sizeof(received));
            }

            nic.received_since_post = 0;
        }

        const uint64_t timeout = ((nic.generate_remaining > 0) || TcpTimerRunning(&nic)) ? POLL_US : CHANNEL_WAIT_FOREVER;
        ChannelRequest from = {0};
        const int received = sc_ChannelReceiveFrom(nic.channel, timeout, &from);

        if (received >= 0)
        {
            Serve(&nic, from.client, (uint32_t)received);
        }
        else if (received == CHANNEL_CLIENT_EXITED)
        {
            ClientExited(&nic, from.client);
        }
        else if (received == CHANNEL_QUIESCE)
        {
            //  The next driver takes up the rings where their positions say; frames yet to be generated are not passed on.

            HandOver(&nic);
        }
        else if ((received != CHANNEL_EVENT) && (received != CHANNEL_TIMED_OUT))
        {
            return 1;
        }
    }
}
