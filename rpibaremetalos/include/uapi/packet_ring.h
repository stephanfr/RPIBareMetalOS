// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Packet rings: Ethernet frames between the kernel and a NIC driver, in a channel's data area (channels.h).  Part of
//      the user ABI (include/uapi).
//
//  The data area starts with the usual call area, for the channel's own requests and their data, then the ring indices,
//      then a transmit ring and a receive ring of fixed slots.  A slot is a 16-bit length, then the frame: destination,
//      source, ethertype and payload, with no FCS.  The frame starts two bytes into the slot, so its payload (an IP
//      header, say) is 4-byte aligned.
//
//  Each index is a free-running uint32_t count, so head - tail is the number of frames waiting and a frame's slot is
//      its count modulo PACKET_RING_SLOTS.  Each side writes only its own two, with release ordering, and reads the
//      other side's with acquire:
//
//      transmit: the kernel fills slot TX head, advances TX head and signals the channel; the driver sends the frame,
//                then advances TX tail.
//      receive:  the driver fills slot RX head and advances RX head; the kernel copies the frame out, then advances
//                RX tail.  After each batch the driver posts PACKET_RING_POST_RECEIVED.
//
//  The kernel treats everything the driver writes as untrusted: an index more than PACKET_RING_SLOTS from its partner,
//      or a slot length over PACKET_RING_MAX_FRAME, is a protocol error, and the kernel restarts the driver.  When the
//      driver's process is released, the kernel resets all four indices to 0 before its successor starts.
//
//  Posts (sc_ChannelPost) begin with a uint32_t kind.  The driver posts PACKET_RING_POST_STATUS when it opens the
//      channel and whenever its link changes.

#include <stdint.h>

#include "channels.h"

#define PACKET_RING_CALL_AREA_SIZE      0x10000

#define PACKET_RING_INDICES_OFFSET      0x10000
#define PACKET_RING_TX_HEAD_OFFSET      (PACKET_RING_INDICES_OFFSET + 0x00)     /* the kernel's */
#define PACKET_RING_TX_TAIL_OFFSET      (PACKET_RING_INDICES_OFFSET + 0x40)     /* the driver's */
#define PACKET_RING_RX_HEAD_OFFSET      (PACKET_RING_INDICES_OFFSET + 0x80)     /* the driver's */
#define PACKET_RING_RX_TAIL_OFFSET      (PACKET_RING_INDICES_OFFSET + 0xC0)     /* the kernel's */

#define PACKET_RING_SLOTS               32          /* a power of two, so a count's slot survives the count wrapping */
#define PACKET_RING_SLOT_SIZE           0x800
#define PACKET_RING_FRAME_OFFSET        2           /* the frame, after the slot's uint16_t length */
#define PACKET_RING_MAX_FRAME           1514        /* a 14-byte header and 1500 bytes of payload */
#define PACKET_RING_MIN_FRAME           14

#define PACKET_RING_TX_OFFSET           0x11000
#define PACKET_RING_RX_OFFSET           (PACKET_RING_TX_OFFSET + PACKET_RING_SLOTS * PACKET_RING_SLOT_SIZE)
#define PACKET_RING_DATA_SIZE           (PACKET_RING_RX_OFFSET + PACKET_RING_SLOTS * PACKET_RING_SLOT_SIZE)

#define PACKET_RING_MAC_LENGTH          6

#define PACKET_RING_POST_STATUS         1
#define PACKET_RING_POST_RECEIVED       2

typedef struct PacketRingStatusPost
{
    uint32_t kind;                                  //  PACKET_RING_POST_STATUS
    uint32_t link_up;                               //  0 or 1
    uint32_t mtu;                                   //  at most PACKET_RING_MAX_FRAME - 14
    uint8_t mac[PACKET_RING_MAC_LENGTH];            //  the interface's own address
    uint8_t reserved[2];
} PacketRingStatusPost;

typedef struct PacketRingReceivedPost
{
    uint32_t kind;                                  //  PACKET_RING_POST_RECEIVED
} PacketRingReceivedPost;

//  The test NIC (userland/drivers/test_nic/): a simulated LAN for `test net`, on its own channel.  Of the frames the
//      kernel sends, it echoes those of TEST_NIC_ETHERTYPE, source and destination swapped.  It is also the host
//      TEST_NIC_PEER_ADDRESS at the peer MAC, the kernel's gateway: it answers ARP for that address, and ICMP echo
//      to that address and to any address off 10.0.2.0/24, except TEST_NIC_UNREACHABLE_ADDRESS, for which it
//      answers host unreachable.  At that address it also echoes UDP on TEST_NIC_ECHO_PORT, serves DHCP with one
//      lease, TEST_NIC_LEASE_ADDRESS/24 with itself as router and DNS server, and answers DNS for TEST_NIC_DNS_NAME
//      alone.  It takes TCP connections there to an echo and a discard service, receiving only in order, and resets
//      a segment for any other port or for no connection.  Each request is a TestNicRequest with a TestNicReply.

#define CHANNEL_NAME_TEST_NIC           "test-nic"

#define TEST_NIC_REQUEST_GENERATE       1       /* send 'count' frames of 'length' bytes, ethertype TEST_NIC_ETHERTYPE */
#define TEST_NIC_REQUEST_COUNTERS       2
#define TEST_NIC_REQUEST_BREAK_RING     3       /* misbehave as 'count' says: TEST_NIC_BREAK_* */
#define TEST_NIC_REQUEST_SET_LINK       4       /* 'count' 0 or 1: post a status with the link down or up */
#define TEST_NIC_REQUEST_PING           5       /* ARP for 'address', then send it 'count' echo requests */
#define TEST_NIC_REQUEST_DISCARD        6       /* ignore the next 'count' frames the kernel sends */
#define TEST_NIC_REQUEST_SEND_HOSTILE   7       /* the TEST_NIC_HOSTILE_* frames, to 'address' */
#define TEST_NIC_REQUEST_SET_LEASE      8       /* DHCP leases last 'count' seconds, from the next ACK */
#define TEST_NIC_REQUEST_NAK            9       /* refuse the next 'count' DHCP requests */
#define TEST_NIC_REQUEST_FRAGMENT       10      /* send the next 'count' UDP datagrams in two fragments, the last first */
#define TEST_NIC_REQUEST_REFUSE         11      /* answer the next 'count' datagrams to its DNS or echo port with port unreachable */
#define TEST_NIC_REQUEST_SEND_UDP       12      /* a datagram from the peer to 'address', port 'length' */
#define TEST_NIC_REQUEST_REDIRECT       13      /* redirect the next 'count' echo requests for off-link hosts to
                                                   TEST_NIC_ROUTER_ADDRESS, still answering them */
#define TEST_NIC_REQUEST_TCP_DROP       14      /* drop the next 'count' TCP segments with data the kernel sends */
#define TEST_NIC_REQUEST_TCP_ZERO_WINDOW 15     /* offer every TCP connection no window for 'count' ms, then open it */
#define TEST_NIC_REQUEST_TCP_RESET      16      /* reset every TCP connection at once */

#define TEST_NIC_BREAK_RX_HEAD          1       /* move RX head far past RX tail */
#define TEST_NIC_BREAK_OVERSIZE_SLOT    2       /* a slot whose length is over PACKET_RING_MAX_FRAME */
#define TEST_NIC_BREAK_BAD_POST         3       /* a post of an unknown kind */

#define TEST_NIC_ETHERTYPE              0x88B5  /* IEEE local experimental */

#define TEST_NIC_PEER_ADDRESS           0x0A000202U     /* 10.0.2.2 */
#define TEST_NIC_UNREACHABLE_ADDRESS    0xC0000201U     /* 192.0.2.1 */
#define TEST_NIC_ROUTER_ADDRESS         0x0A000203U     /* 10.0.2.3, a second gateway with its own MAC */
#define TEST_NIC_PING_IDENTIFIER        0x7E57

#define TEST_NIC_LEASE_ADDRESS          0x0A00020FU     /* 10.0.2.15 */
#define TEST_NIC_DEFAULT_LEASE          3600
#define TEST_NIC_DNS_NAME               "peer.tnic"     /* answered with TEST_NIC_PEER_ADDRESS */
#define TEST_NIC_DNS_TTL                60
#define TEST_NIC_ECHO_PORT              7
#define TEST_NIC_MAX_PINGS              16
#define TEST_NIC_TCP_ECHO_PORT          7       /* sends back what it receives, and finishes once the kernel has */
#define TEST_NIC_TCP_DISCARD_PORT       9       /* keeps nothing, and finishes once the kernel has */
#define TEST_NIC_TCP_CONNECTIONS        4       /* a SYN past these is dropped */
#define TEST_NIC_TCP_WINDOW             8192    /* the most it offers; an echo connection's is the room left to echo */

/* What SEND_HOSTILE sends: malformed IP and ARP, each of which the kernel's stack must count and ignore. */

#define TEST_NIC_HOSTILE_IP_MALFORMED   5       /* bad checksum, total length past the frame, header length 16,
                                                   version 6, and a truncated header */
#define TEST_NIC_HOSTILE_FRAGMENTS      1       /* more fragments set, in a length that isn't a multiple of 8 */
#define TEST_NIC_HOSTILE_ICMP_MALFORMED 1       /* bad checksum */
#define TEST_NIC_HOSTILE_UNKNOWN        1       /* an IP protocol the kernel doesn't speak */
#define TEST_NIC_HOSTILE_ARP_MALFORMED  1       /* hardware address length 8 */

typedef struct TestNicRequest
{
    uint32_t kind;
    uint32_t count;
    uint32_t length;
    uint32_t address;                           //  IPv4, host order
} TestNicRequest;

typedef struct TestNicReply
{
    int32_t result;                             //  0, or -1 for a request it doesn't know or can't do
    uint32_t frames_echoed;                     //  counters since the driver started
    uint32_t frames_generated;
    uint32_t frames_dropped;                    //  frames it had to send that the receive ring had no room for
    uint32_t bad_frames;                        //  transmit slots with an impossible length
    uint32_t frames_discarded;                  //  on a DISCARD request
    uint32_t frames_ignored;                    //  nothing it answers
    uint32_t arp_answered;
    uint32_t echoes_answered;                   //  echo replies and host-unreachables sent
    uint32_t ping_replies;                      //  echo replies to its own pings
    uint32_t dhcp_offers;
    uint32_t dhcp_acks;
    uint32_t dhcp_naks;
    uint32_t dhcp_releases;
    uint32_t dns_answered;                      //  addresses and name errors alike
    uint32_t udp_echoed;
    uint32_t port_unreachables;                 //  ICMP errors the kernel sent it
    uint32_t protocol_unreachables;
    uint32_t frames_via_router;                 //  IPv4 frames the kernel sent to TEST_NIC_ROUTER_ADDRESS's MAC
    uint32_t tcp_accepted;                      //  connections whose handshake finished
    uint32_t tcp_finished;                      //  connections closed both ways
    uint32_t tcp_bytes_received;                //  in order, by either service
    uint32_t tcp_out_of_order;                  //  segments with data past what it has, dropped and acknowledged
    uint32_t tcp_dropped;                       //  segments with data dropped on a TCP_DROP request
    uint32_t tcp_resent;                        //  its own segments sent again when their timer ran out
    uint32_t tcp_resets_sent;
} TestNicReply;

//  A generated frame's payload starts with its sequence number, little-endian, counting from 0 per request; the
//      remaining bytes are (sequence + offset) & 0xFF.
