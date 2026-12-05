// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <chrono>
#include <result>
#include <string_view>

#include <minimaltcpip.h>

class RingNetworkInterface;

//  The kernel's network: its interfaces, and the network task that runs the stack over the configured ones.  An
//      interface's frames go to the stack only while it is configured; until then a test may take them itself.

//  Creates the stack and registers the interfaces.  Once, at boot, after InitializeChannels() and before interrupts or
//      any other task start, since some calls read the stack without its lock.  False if the stack can't be created.

bool InitializeNetwork();

//  Once, after the task manager is running.

bool StartNetworkTask();

typedef enum class NetworkResult : uint32_t
{
    SUCCESS = 0,
    NO_SUCH_INTERFACE,
    BAD_PREFIX,
    BAD_ADDRESS,
    BAD_GATEWAY,
    BAD_DNS_SERVER,
    TABLE_FULL,
    NOT_CONFIGURED,
    NO_ADDRESS, //  none in use: being checked, taken by another host, or no lease yet
    NOT_DHCP,
} NetworkResult;

//  Interfaces are registered at boot and kept for good, so a reference to one stays valid.

using NetworkInterfaceResult = minstd::reference_result<NetworkResult, minimaltcpip::network_interface>;
using RingNetworkInterfaceResult = minstd::reference_result<NetworkResult, RingNetworkInterface>;

//  The test NIC's interface: its driver runs only while `test net` wants it.

constexpr minstd::string_view TEST_NIC_INTERFACE_NAME("tnic0");

RingNetworkInterfaceResult GetTestNicInterface();

//  The WiFi chip's interface, on boards that have one: the wifi channel's rings.  Its frames flow while a network is
//      joined.  The WiFi proxy owns the channel's listener and passes the ring's posts on.

constexpr minstd::string_view WIFI_INTERFACE_NAME("wlan0");

RingNetworkInterfaceResult GetWiFiInterface();

//  At most network_stack_limits::MAX_NETWORK_INTERFACES.

bool RegisterNetworkInterface(minimaltcpip::network_interface &interface);
uint32_t NetworkInterfaceCount();
NetworkInterfaceResult GetNetworkInterface(uint32_t index);
NetworkInterfaceResult FindNetworkInterface(minstd::string_view name);

//  The address is used once ARP finds no other host on it, within address_claim::MAX_CHECK_MS; GetAddressStatus()
//      tells when.  Reconfiguring an interface empties its ARP cache and stops its DHCP client; a configuration that is
//      refused leaves the old one in place.

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const minimaltcpip::network_stack::configuration &configuration);

//  Configures the interface by DHCP: bound at once with no address, which the lease then sets.

NetworkResult StartDhcp(minstd::string_view name);

//  Releases a DHCP lease, first waiting up to network_stack::MAX_RELEASE_WAIT for ARP to find the server, so the
//      caller must be able to block.  On return the stack no longer takes the interface's frames.

NetworkResult DeconfigureNetworkInterface(minstd::string_view name);

//  Each of these fails with NOT_CONFIGURED for an interface that isn't configured.  GetDhcpStatus() fails with
//      NOT_DHCP for a static configuration.

using ConfigurationResult = minstd::value_result<NetworkResult, minimaltcpip::network_stack::configuration>;
using DhcpStatusResult = minstd::value_result<NetworkResult, minimaltcpip::network_stack::dhcp_status>;
using AddressStatusResult = minstd::value_result<NetworkResult, minimaltcpip::network_stack::address_state>;

ConfigurationResult GetNetworkInterfaceConfiguration(minstd::string_view name);
DhcpStatusResult GetDhcpStatus(minstd::string_view name);
AddressStatusResult GetAddressStatus(minstd::string_view name);

//  A copy of the ARP entries in use, the first 'count_' of 'entries_'.

struct Neighbours
{
    minimaltcpip::arp_cache::entry entries_[minimaltcpip::arp_cache::ENTRIES];
    uint32_t count_ = 0;
};

using NeighboursResult = minstd::value_result<NetworkResult, Neighbours>;

NeighboursResult GetNeighbours(minstd::string_view name);

uint64_t GetNetworkCounter(minimaltcpip::network_stack::counter counter);

struct PingOutcome
{
    minimaltcpip::network_stack::echo_state state_;      //  never WAITING: TIMED_OUT once the timeout has passed
    minimaltcpip::ipv4_address responder_;
    uint8_t error_type_;
    uint8_t error_code_;
    uint64_t round_trip_us_;
};

using PingResult = minstd::value_result<minimaltcpip::network_stack::start_echo_result_code, PingOutcome>;

//  One echo request, waiting for its answer up to 'timeout'.  Fails when the echo couldn't start.  Any task.

PingResult Ping(minimaltcpip::ipv4_address destination, const minimaltcpip::network_stack::echo_request &request,
                minstd::chrono::milliseconds timeout);

//  A name to an address, through the cache or the DNS server, waiting up to 'timeout'.  WAITING: timed out here.  Fails
//      when too many lookups are running.  Any task.

using ResolveResult = minstd::value_result<minimaltcpip::network_stack::start_lookup_result_code, minimaltcpip::network_stack::lookup_status>;

ResolveResult Resolve(minstd::string_view name, minstd::chrono::milliseconds timeout);

typedef enum class UdpResultCode : uint32_t
{
    SUCCESS = 0,
    TIMED_OUT,
    NO_ROUTE,
    NO_SOCKET,       //  every socket is in use
    BAD_DESTINATION, //  no host can have the address: unspecified, multicast, loopback, or one of ours
    TOO_LONG,        //  past the MTU of the interface it would leave by
    UNREACHABLE,     //  an ICMP error came back about it
    NOT_SENT,        //  the interface refused it: its ring was full, or its link down
} UdpResultCode;

using UdpPayload = minimaltcpip::byte_buffer<minimaltcpip::network_stack::MAX_UDP_PAYLOAD>;
using UdpReplyResult = minstd::value_result<UdpResultCode, UdpPayload>;

//  One datagram to 'destination':'port' from an ephemeral port, then the payload of the first datagram back from
//      there, or an ICMP error about it.  Any task.

UdpReplyResult UdpExchange(minimaltcpip::ipv4_address destination, minimaltcpip::udp_port port, minimaltcpip::byte_view request,
                           minstd::chrono::milliseconds timeout);

struct UdpBlastResult
{
    UdpResultCode state_;           //  SUCCESS once the blast ran, whatever came back
    uint64_t datagrams_;            //  the interface took
    uint64_t full_waits_;           //  its ring was full, and the datagram was sent again later
    uint64_t elapsed_us_;
};

//  Datagrams of 'length' bytes to 'destination':'port' for 'duration', as fast as the interface takes them, for
//      measuring throughput.  The next hop is resolved first, so a host that answers no pings delays the start by
//      the ARP hold time.  Any task.

UdpBlastResult UdpBlast(minimaltcpip::ipv4_address destination, minimaltcpip::udp_port port, size_t length, minstd::chrono::milliseconds duration);

//  The stack's clock, the physical timer's: what its deadlines and lease times count on.

minimaltcpip::stack_time StackNow();

minstd::string_view ToString(NetworkResult result);
minstd::string_view ToString(UdpResultCode result);

//  What became of a name: "timed out" while its lookup is still WAITING.

minstd::string_view ToString(const ResolveResult &result);

//  How a ping ended, or why it couldn't start.

minstd::string_view ToString(const PingResult &result);
