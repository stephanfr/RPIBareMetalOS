// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The network channel: sockets, name lookups and pings over the network service's TCP/IP stack.  Part of the user ABI
//      (include/uapi): plain C, also included by the kernel.
//
//  A request is a NetworkRequest, the reply a NetworkReply.  What a client opens is a handle, its own until it closes it or
//      exits.  A handle from before the service restarted gives NETWORK_STALE_HANDLE, never another's socket.  Replacing the
//      service with 'service swap' keeps handles and what they stand for, unless it is told to drop the state.
//
//  No request waits for the network.  Where there is nothing yet, the result is NETWORK_WOULD_BLOCK, and the client is
//      notified (CHANNEL_EVENT_BIT, channels.h) once that may have changed.  So a client asks until NETWORK_WOULD_BLOCK, and
//      only then waits: a change before that may not be told again.
//
//      NETWORK_CONNECT -> handle; NETWORK_STATE until it isn't NETWORK_WOULD_BLOCK; NETWORK_SEND and NETWORK_RECEIVE; NETWORK_CLOSE
//
//  Notifications merge.  A client with several handles asks NETWORK_EVENTS which of them changed.  After a swap it is told
//      that all of them may have.
//
//  The kernel, as a client, is told by a post, a NetworkPost.
//
//  What a program may open is in its record, on its lines for this channel (program_record.h): all else is NETWORK_NOT_PERMITTED.
//
//      channel network listen-tcp 5432 connections 100

#include <stdint.h>

#include "channels.h"

#define CHANNEL_NAME_NETWORK            "network"

//  The service's argument: the NICs it drives, which number its interfaces in this order.

#define NETWORK_ARGUMENT_TEST_NIC       1
#define NETWORK_ARGUMENT_WIFI           2

#define NETWORK_DATA_SIZE               0x10000
#define NETWORK_NAME_MAX                253         /* a host name, not NUL terminated */
#define NETWORK_PING_MAX                1400        /* bytes of data in a ping */

#define NETWORK_SCOPE_CONNECT           "connect"       /* TCP connections to any host */
#define NETWORK_SCOPE_LISTEN_TCP        "listen-tcp"    /* and accept, on this port; a line may have several */
#define NETWORK_SCOPE_LISTEN_ANY        "listen-any"    /* on every port */
#define NETWORK_SCOPE_UDP               "udp"
#define NETWORK_SCOPE_LOOKUP            "lookup"
#define NETWORK_SCOPE_PING              "ping"
#define NETWORK_SCOPE_STATUS            "status"        /* of the interfaces, and the stack's counters */
#define NETWORK_SCOPE_CONNECTIONS       "connections"   /* how many the client may have when it makes or accepts another: at most the service's own limit */

#define NETWORK_UNDERSTANDS             "connect listen-tcp listen-any udp lookup ping status connections"

#define NETWORK_INTERFACE               1       /* interface -> its NetworkInterface, in the data area */
#define NETWORK_CONFIGURE               2       /* interface, a NetworkConfiguration in the data area; for the kernel only */
#define NETWORK_CONNECT                 3       /* address, flags -> handle, a TCP connection */
#define NETWORK_LISTEN                  4       /* address.port, flags -> handle */
#define NETWORK_ACCEPT                  5       /* a listener's handle -> handle, address: the peer's */
#define NETWORK_OPEN_UDP                6       /* address.port, or 0 for any -> handle, address.port */
#define NETWORK_SEND                    7       /* handle, the bytes in the data area, for UDP address -> size: how much was taken */
#define NETWORK_RECEIVE                 8       /* handle, length -> up to that many bytes, in the data area; for UDP one datagram,
                                                   address, and size: all of the datagram's length */
#define NETWORK_SHUTDOWN                9       /* handle: sends no more after what is queued, and can still receive */
#define NETWORK_ABORT                   10      /* handle: ends the connection at once */
#define NETWORK_CLOSE                   11      /* handle, of any kind; the service finishes sending what is queued */
#define NETWORK_STATE                   12      /* handle -> see below */
#define NETWORK_LOOKUP                  13      /* name -> handle */
#define NETWORK_PING                    14      /* address, length, sequence, timeout_ms -> handle */
#define NETWORK_EVENTS                  15      /* -> a NetworkEvent for each of the client's handles that changed since it last asked */
#define NETWORK_DHCP                    16      /* interface -> its NetworkDhcp; NETWORK_NOT_FOUND if DHCP is off */
#define NETWORK_IPV6_STATUS             17      /* interface -> its NetworkIpv6Status */
#define NETWORK_NEIGHBOURS              18      /* interface -> a NetworkNeighbour for each it knows, of both families */
#define NETWORK_COUNTERS                19      /* -> a NetworkCounter for each the stack has */
#define NETWORK_TRACE                   20      /* interface: keeps the next ARP, unicast IPv4 and IPv6 frames; for the kernel only */
#define NETWORK_TRACED                  21      /* interface, sequence: which frame, from 0 -> its description, text without a NUL;
                                                   NETWORK_NOT_FOUND past the last; for the kernel only */

//  NETWORK_STATE is NETWORK_WOULD_BLOCK while a connection is being made, a name looked up or a ping answered.  Then:
//
//      connection      NETWORK_SUCCESS while it is open, NETWORK_ENDED once both ends have finished and all is acknowledged,
//                      else why it ended; address: the peer's
//      lookup          NETWORK_SUCCESS with one or two NetworkAddress in the data area, the one to try first in front, else why not;
//                      size: the queries sent, 0 for an answer from the cache
//      ping            NETWORK_SUCCESS, or why not; address: who answered; size: an ICMP error's type * 256 + its code
//      others          NETWORK_SUCCESS

#define NETWORK_FLAG_NO_DELAY           1       /* small segments are sent at once */
#define NETWORK_FLAGS                   NETWORK_FLAG_NO_DELAY

#define NETWORK_IPV4                    4
#define NETWORK_IPV6                    6

typedef struct NetworkAddress
{
    uint32_t family;                    /* NETWORK_IPV4 or NETWORK_IPV6 */
    uint32_t port;                      /* where one is meant */
    uint8_t bytes[16];                  /* in network order; an IPv4 address is the first four, and the rest 0 */
} NetworkAddress;

typedef struct NetworkRequest
{
    uint32_t operation;
    uint32_t interface;                 /* from 1; 0: the service chooses.  A link-local address may need one */
    uint64_t handle;
    NetworkAddress address;
    uint32_t length;
    uint32_t flags;
    uint32_t timeout_ms;
    uint32_t sequence;
    uint32_t name_length;
    char name[NETWORK_NAME_MAX + 3];
} NetworkRequest;

#define NETWORK_SUCCESS                 0
#define NETWORK_WOULD_BLOCK             -1
#define NETWORK_BAD_REQUEST             -2
#define NETWORK_BAD_HANDLE              -3      /* not one the client has open, or not of a kind that can do this */
#define NETWORK_STALE_HANDLE            -4      /* from before the service restarted, or was swapped without its state */
#define NETWORK_NOT_PERMITTED           -5      /* for the kernel only, or not in the client's record */
#define NETWORK_NO_ROOM                 -6      /* too many open, by this client or by all */
#define NETWORK_NO_SUCH_INTERFACE       -7
#define NETWORK_BAD_ADDRESS             -8      /* no host can have it, or it is one of ours */
#define NETWORK_NO_ROUTE                -9
#define NETWORK_AMBIGUOUS_LINK          -10     /* a link-local address, and several interfaces it could be on */
#define NETWORK_PORT_IN_USE             -11
#define NETWORK_TOO_LONG                -12
#define NETWORK_NOT_SENT                -13     /* the interface's queue was full: try again */
#define NETWORK_ENDED                   -14     /* the peer has finished, and everything it sent has been read */
#define NETWORK_CLOSED                  -15     /* by this end */
#define NETWORK_REFUSED                 -16
#define NETWORK_RESET                   -17
#define NETWORK_UNREACHABLE             -18     /* an ICMP error */
#define NETWORK_TIMED_OUT               -19
#define NETWORK_ADDRESS_LOST            -20     /* its local address went out of use */
#define NETWORK_NOT_FOUND               -21     /* no such name, or no address for it */
#define NETWORK_NO_SERVER               -22     /* no DNS server to ask */
#define NETWORK_SERVER_FAILED           -23
#define NETWORK_BUSY                    -24     /* the interface is giving its lease back */
#define NETWORK_UNRESOLVED              -25     /* the next hop doesn't answer ARP or neighbour discovery */
#define NETWORK_BAD_PREFIX              -26
#define NETWORK_BAD_GATEWAY             -27
#define NETWORK_BAD_DNS_SERVER          -28
#define NETWORK_MTU_TOO_SMALL           -29     /* the link carries less than IPv6 needs */

typedef struct NetworkReply
{
    int32_t result;
    uint32_t length;                    /* bytes in the data area */
    uint64_t handle;
    uint64_t size;
    NetworkAddress address;
} NetworkReply;

#define NETWORK_READABLE                1       /* receive, or accept */
#define NETWORK_WRITABLE                2       /* send: a connection was made, or has room again */
#define NETWORK_SETTLED                 4       /* a connection ended, or a lookup or ping is done: NETWORK_STATE */

typedef struct NetworkEvent
{
    uint64_t handle;
    uint32_t events;
    uint32_t reserved;
} NetworkEvent;

#define NETWORK_POST_CHANGED            1       /* one of the kernel's handles, or an interface */

typedef struct NetworkPost
{
    uint32_t kind;
} NetworkPost;

//  What an interface is to do for one family, leaving the other as it is.

#define NETWORK_OFF                     0       /* gives a DHCP lease back first */
#define NETWORK_STATIC                  1
#define NETWORK_AUTOMATIC               2       /* DHCP, or for IPv6 what routers advertise */

#define NETWORK_SECRET_LENGTH           32

typedef struct NetworkConfiguration
{
    uint32_t family;
    uint32_t mode;
    uint32_t prefix_length;             /* this and the next three for NETWORK_STATIC, and for NETWORK_AUTOMATIC with IPv6: */
    uint8_t address[16];                /* in addition to what routers advertise, if not all 0 */
    uint8_t gateway[16];                /* all 0: none */
    uint8_t dns_server[16];
    uint8_t identifier_secret[NETWORK_SECRET_LENGTH];   /* IPv6: the same one gives the same addresses; all 0: new ones each time */
} NetworkConfiguration;

#define NETWORK_INTERFACE_NAME_LENGTH   16      /* including the terminating NUL */
#define NETWORK_INTERFACE_ADDRESSES     4       /* of IPv6 */

#define NETWORK_ADDRESS_NONE            0
#define NETWORK_ADDRESS_CHECKING        1       /* that no other host has it: not used yet */
#define NETWORK_ADDRESS_IN_USE          2
#define NETWORK_ADDRESS_CONFLICT        3       /* another host has it */

typedef struct NetworkInterfaceAddress
{
    uint8_t bytes[16];
    uint32_t prefix_length;
    uint32_t state;
} NetworkInterfaceAddress;

typedef struct NetworkInterface
{
    char name[NETWORK_INTERFACE_NAME_LENGTH];
    uint8_t mac[6];
    uint8_t reserved[2];
    uint32_t link_up;
    uint32_t mtu;
    NetworkInterfaceAddress ipv4;       /* its first four bytes */
    uint8_t gateway[4];
    uint8_t dns_server[4];
    uint32_t ipv4_mode;                 /* NETWORK_OFF once a lease has been given back */
    uint32_t ipv6_count;
    NetworkInterfaceAddress ipv6[NETWORK_INTERFACE_ADDRESSES];
    uint64_t frames_received;           /* these since the service started */
    uint64_t bytes_received;
    uint64_t frames_sent;
    uint64_t bytes_sent;
} NetworkInterface;

//  Times are milliseconds on the physical counter, CNTPCT_EL0.

#define NETWORK_NEVER                   0x7FFFFFFFFFFFFFFFLL

#define NETWORK_DHCP_STOPPED            0
#define NETWORK_DHCP_SELECTING          1
#define NETWORK_DHCP_REQUESTING         2
#define NETWORK_DHCP_REBOOTING          3       /* asking whether the lease is still good, as the link came up */
#define NETWORK_DHCP_CHECKING           4       /* that no other host has the address */
#define NETWORK_DHCP_BOUND              5
#define NETWORK_DHCP_RENEWING           6
#define NETWORK_DHCP_REBINDING          7

typedef struct NetworkDhcp
{
    uint32_t state;
    uint8_t address[4];                 /* this and the rest of the lease all 0: none */
    uint32_t prefix_length;
    uint8_t gateway[4];
    uint8_t dns_server[4];
    uint8_t server[4];
    uint32_t lease_seconds;             /* 0xFFFFFFFF: for good */
    int64_t acquired;
    int64_t renew;
    int64_t rebind;
    int64_t expires;
    uint32_t discovers;                 /* messages, then what became of leases, since DHCP was started */
    uint32_t requests;
    uint32_t offers;
    uint32_t acks;
    uint32_t naks;
    uint32_t ignored;
    uint32_t leases;
    uint32_t renewals;
    uint32_t losses;
    uint32_t releases;
    uint32_t declines;
    uint32_t defenses;
} NetworkDhcp;

//  How far an interface's IPv6 reaches.

#define NETWORK_REACH_OFF               0
#define NETWORK_REACH_CHECKING          1       /* nowhere yet */
#define NETWORK_REACH_LINK              2
#define NETWORK_REACH_GLOBAL            3
#define NETWORK_REACH_CONFLICT          4       /* nowhere: other hosts have every address it tried */

#define NETWORK_SOURCE_LINK_LOCAL       0
#define NETWORK_SOURCE_STATIC           1
#define NETWORK_SOURCE_SLAAC            2
#define NETWORK_SOURCE_DHCPV6           3

#define NETWORK_DHCPV6_STOPPED          0
#define NETWORK_DHCPV6_IDLE             1       /* started, and asked for nothing */
#define NETWORK_DHCPV6_SOLICITING       2
#define NETWORK_DHCPV6_REQUESTING       3
#define NETWORK_DHCPV6_BOUND            4
#define NETWORK_DHCPV6_RENEWING         5
#define NETWORK_DHCPV6_REBINDING        6
#define NETWORK_DHCPV6_CONFIRMING       7
#define NETWORK_DHCPV6_DECLINING        8
#define NETWORK_DHCPV6_INFORMING        9
#define NETWORK_DHCPV6_INFORMED         10

#define NETWORK_IPV6_ROUTERS            2

typedef struct NetworkIpv6Address
{
    uint8_t bytes[16];
    uint32_t prefix_length;
    uint32_t state;                     /* NETWORK_ADDRESS_* */
    uint32_t source;
    uint32_t deprecated;                /* in use, but not for new connections */
    int64_t preferred_until;
    int64_t valid_until;
} NetworkIpv6Address;

typedef struct NetworkIpv6Router
{
    uint8_t address[16];
    int64_t expires;
} NetworkIpv6Router;

typedef struct NetworkIpv6Status
{
    uint32_t reach;
    uint32_t managed;                   /* a router says that addresses come from DHCPv6 */
    uint32_t other_configuration;       /* or that the rest does */
    uint32_t dhcpv6_state;
    uint8_t dns_server[16];             /* all 0: none */
    uint8_t lease_address[16];          /* DHCPv6's, all 0: none */
    int64_t lease_renew;
    int64_t lease_rebind;
    int64_t lease_preferred_until;
    int64_t lease_valid_until;
    uint32_t address_count;
    uint32_t router_count;
    NetworkIpv6Address addresses[NETWORK_INTERFACE_ADDRESSES];
    NetworkIpv6Router routers[NETWORK_IPV6_ROUTERS];
} NetworkIpv6Status;

#define NETWORK_NEIGHBOUR_RESOLVING     1       /* it has no MAC yet */
#define NETWORK_NEIGHBOUR_REACHABLE     2       /* this alone for IPv4 */
#define NETWORK_NEIGHBOUR_STALE         3
#define NETWORK_NEIGHBOUR_DELAY         4
#define NETWORK_NEIGHBOUR_PROBE         5

typedef struct NetworkNeighbour
{
    NetworkAddress address;
    uint32_t state;
    uint8_t mac[6];
    uint8_t reserved[2];
} NetworkNeighbour;

#define NETWORK_COUNTER_NAME_LENGTH     32      /* including the terminating NUL */

typedef struct NetworkCounter
{
    char name[NETWORK_COUNTER_NAME_LENGTH];
    uint64_t value;
} NetworkCounter;
