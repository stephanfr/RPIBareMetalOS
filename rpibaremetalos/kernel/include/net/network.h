// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <chrono>

#include "net/arp.h"
#include "net/ipv4_address.h"
#include "net/network_stack.h"

class RingNetworkInterface;

//  The kernel's network: its interfaces, and the network task that runs the stack over the configured ones.  An
//      interface's frames go to the stack only while it is configured; until then a test may take them itself.

//  Registers the interfaces.  Once, at boot, after InitializeChannels() and before the driver manager starts.

void InitializeNetwork();

//  Once, after the task manager is running.

bool StartNetworkTask();

//  The test NIC's interface, "tnic0": its driver runs only while `test net` wants it.

constexpr const char *TEST_NIC_INTERFACE_NAME = "tnic0";

//  The WiFi chip's interface, on boards that have one: the wifi channel's rings.  Its frames flow while a network is
//      joined.  The WiFi proxy owns the channel's listener and passes the ring's posts on.

constexpr const char *WIFI_INTERFACE_NAME = "wlan0";

RingNetworkInterface *GetWiFiInterface();

typedef enum class NetworkResult : uint32_t
{
    SUCCESS = 0,
    NO_SUCH_INTERFACE,
    BAD_CONFIGURATION,
    NOT_CONFIGURED,
} NetworkResult;

//  Reconfiguring an interface empties its ARP cache and stops its DHCP client.

NetworkResult ConfigureNetworkInterface(const char *name, const NetworkStack::Configuration &configuration);

//  Configures the interface by DHCP: bound at once with no address, which the lease then sets.

NetworkResult StartDhcp(const char *name);

//  Releases a DHCP lease.  On return the stack no longer takes the interface's frames.

NetworkResult DeconfigureNetworkInterface(const char *name);

//  An interface waiting for its first lease reads as configured, with an unspecified address.

bool GetNetworkInterfaceConfiguration(const char *name, NetworkStack::Configuration &configuration);
bool GetDhcpStatus(const char *name, NetworkStack::DhcpStatus &status);

//  A copy of the interface's ARP entries in use; how many.

uint32_t GetNeighbours(const char *name, ArpCache::Entry *entries, uint32_t capacity);

uint64_t GetNetworkCounter(NetworkStack::Counter counter);

struct PingResult
{
    NetworkStack::EchoState state;      //  WAITING: timed out; FREE: too many pings at once
    IPv4Address responder;
    uint8_t error_type;
    uint8_t error_code;
    uint64_t round_trip_us;
};

//  One echo request, waiting for its answer up to 'timeout'.  Any task.

PingResult Ping(IPv4Address destination, uint16_t sequence, size_t payload_length, minstd::chrono::milliseconds timeout);

struct ResolveResult
{
    NetworkStack::LookupState state;    //  WAITING: timed out here; FREE: too many lookups at once
    IPv4Address address;
    bool cached;
    uint32_t queries;
};

//  A name to an address, through the cache or the DNS server, waiting up to 'timeout'.  Any task.

ResolveResult Resolve(const char *name, minstd::chrono::milliseconds timeout);

typedef enum class UdpExchangeResult : uint32_t
{
    REPLIED = 0,
    TIMED_OUT,
    NO_ROUTE,
    NO_SOCKET,      //  every socket is in use
} UdpExchangeResult;

//  One datagram to 'destination':'port' from an ephemeral port, then the first datagram back from there, into
//      'reply'.  Any task.

UdpExchangeResult UdpExchange(IPv4Address destination, uint16_t port, const uint8_t *request, size_t length, uint8_t *reply,
                              size_t capacity, size_t &reply_length, minstd::chrono::milliseconds timeout);

struct UdpBlastResult
{
    UdpExchangeResult state;        //  REPLIED once the blast ran, whatever came back
    uint64_t datagrams;             //  the interface took
    uint64_t full_waits;            //  its ring was full, and the datagram was sent again later
    uint64_t elapsed_us;
};

//  Datagrams of 'length' bytes to 'destination':'port' for 'duration', as fast as the interface takes them, for
//      measuring throughput.  The next hop is resolved first, so a host that answers no pings delays the start by
//      the ARP hold time.  Any task.

UdpBlastResult UdpBlast(IPv4Address destination, uint16_t port, size_t length, minstd::chrono::milliseconds duration);

const char *ToString(NetworkResult result);
const char *ToString(UdpExchangeResult result);
