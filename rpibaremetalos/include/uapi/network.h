// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The network channel: sockets, name lookups and pings over the network service's TCP/IP stack.  Part of the user ABI
//      (include/uapi): plain C, also included by the kernel.
//
//  A request is a NetworkRequest, the reply a NetworkReply.  What a client opens is a handle, its own until it closes it or
//      exits.  A handle from before the service restarted gives NETWORK_STALE_HANDLE, never another's socket.
//
//  No request waits for the network.  Where there is nothing yet, the result is NETWORK_WOULD_BLOCK, and the client is
//      notified (CHANNEL_EVENT_BIT, channels.h) once that may have changed.  So a client asks until NETWORK_WOULD_BLOCK, and
//      only then waits: a change before that may not be told again.
//
//      NETWORK_CONNECT -> handle; NETWORK_STATE until it isn't NETWORK_WOULD_BLOCK; NETWORK_SEND and NETWORK_RECEIVE; NETWORK_CLOSE
//
//  Notifications merge.  A client with several handles asks NETWORK_EVENTS which of them changed.
//
//  The kernel, as a client, is told by a post, a NetworkPost.

#include <stdint.h>

#include "channels.h"

#define CHANNEL_NAME_NETWORK            "network"

//  The service's argument: the NICs it drives, which number its interfaces in this order.

#define NETWORK_ARGUMENT_TEST_NIC       1
#define NETWORK_ARGUMENT_WIFI           2

#define NETWORK_DATA_SIZE               0x10000
#define NETWORK_NAME_MAX                253         /* a host name, not NUL terminated */
#define NETWORK_PING_MAX                1400        /* bytes of data in a ping */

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

//  NETWORK_STATE is NETWORK_WOULD_BLOCK while a connection is being made, a name looked up or a ping answered.  Then:
//
//      connection      NETWORK_SUCCESS while it is open, NETWORK_ENDED once both ends have finished and all is acknowledged,
//                      else why it ended; address: the peer's
//      lookup          NETWORK_SUCCESS with one or two NetworkAddress in the data area, the one to try first in front, else why not
//      ping            NETWORK_SUCCESS, or why not; address: who answered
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
#define NETWORK_STALE_HANDLE            -4      /* from before the service restarted */
#define NETWORK_NOT_PERMITTED           -5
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
#define NETWORK_UNREACHABLE             -18     /* an ICMP error, or a next hop that doesn't answer */
#define NETWORK_TIMED_OUT               -19
#define NETWORK_ADDRESS_LOST            -20     /* its local address went out of use */
#define NETWORK_NOT_FOUND               -21     /* no such name, or no address for it */
#define NETWORK_NO_SERVER               -22     /* no DNS server to ask */
#define NETWORK_SERVER_FAILED           -23
#define NETWORK_BUSY                    -24     /* the interface is giving its lease back */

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

typedef struct NetworkConfiguration
{
    uint32_t family;
    uint32_t mode;
    uint32_t prefix_length;             /* this and the rest for NETWORK_STATIC */
    uint8_t address[16];
    uint8_t gateway[16];                /* all 0: none */
    uint8_t dns_server[16];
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
    uint32_t ipv6_count;
    NetworkInterfaceAddress ipv6[NETWORK_INTERFACE_ADDRESSES];
} NetworkInterface;
