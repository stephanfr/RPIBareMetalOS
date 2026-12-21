// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <chrono>
#include <memory_resource>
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
    MTU_TOO_SMALL, //  the link carries less than IPv6 needs, 1280 bytes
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
//      caller must be able to block.  On return the stack no longer takes the interface's frames, and IPv6 is off too.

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

//  IPv6 on the interface, in place of any it had, attaching the interface if it isn't; IPv4 is left as it is.  Without a
//      secret in 'settings', addresses are made from one hashed from the board's serial number and the interface's MAC,
//      so a board keeps its addresses on a network across restarts, and the addresses tell nothing of the MAC.

NetworkResult StartIpv6(minstd::string_view name, const minimaltcpip::ipv6_settings &settings);

//  Sends a DHCPv6 RELEASE if there is a lease.  The interface stays attached, for IPv4.

NetworkResult StopIpv6(minstd::string_view name);

using Ipv6StatusResult = minstd::value_result<NetworkResult, minimaltcpip::ipv6_status>;

Ipv6StatusResult GetIpv6Status(minstd::string_view name);

//  A copy of the IPv6 neighbour entries in use, the first 'count_' of 'entries_'.

struct Ipv6Neighbours
{
    minimaltcpip::neighbour_cache::entry entries_[minimaltcpip::neighbour_cache::ENTRIES];
    uint32_t count_ = 0;
};

using Ipv6NeighboursResult = minstd::value_result<NetworkResult, Ipv6Neighbours>;

Ipv6NeighboursResult GetIpv6Neighbours(minstd::string_view name);

uint64_t GetNetworkCounter(minimaltcpip::network_stack::counter counter);

struct PingOutcome
{
    minimaltcpip::network_stack::echo_state state_;      //  never WAITING: TIMED_OUT once the timeout has passed
    minimaltcpip::ip_address responder_;
    uint8_t error_type_;
    uint8_t error_code_;
    uint64_t round_trip_us_;
};

using PingResult = minstd::value_result<minimaltcpip::network_stack::start_echo_result_code, PingOutcome>;

//  What sends to an address takes a 'zone': the one configured interface to leave by.  A link-local IPv6 address needs it
//      when more than one interface has IPv6 on, as each link has its own: "fe80::1%wlan0" (RFC 4007 11).  Empty: the
//      stack chooses.  A zone that isn't a configured interface has no route.

//  One echo request, waiting for its answer up to 'timeout'.  Fails when the echo couldn't start.  Any task.

PingResult Ping(const minimaltcpip::ip_address &destination, const minimaltcpip::network_stack::echo_request &request,
                minstd::chrono::milliseconds timeout, minstd::string_view zone = {});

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
    AMBIGUOUS_LINK,  //  a link-local address with no zone, and several links it could be on
} UdpResultCode;

using UdpPayload = minimaltcpip::byte_buffer<minimaltcpip::network_stack::MAX_UDP_PAYLOAD>;
using UdpReplyResult = minstd::value_result<UdpResultCode, UdpPayload>;

//  One datagram to 'destination':'port' from an ephemeral port, then the payload of the first datagram back from
//      there, or an ICMP error about it.  Any task.

UdpReplyResult UdpExchange(const minimaltcpip::ip_address &destination, minimaltcpip::udp_port port, minimaltcpip::byte_view request,
                           minstd::chrono::milliseconds timeout, minstd::string_view zone = {});

struct UdpBlastResult
{
    UdpResultCode state_;           //  SUCCESS once the blast ran, whatever came back
    uint64_t datagrams_;            //  the interface took
    uint64_t full_waits_;           //  its ring was full, and the datagram was sent again later
    uint64_t elapsed_us_;
};

//  Datagrams of 'length' bytes to 'destination':'port' for 'duration', as fast as the interface takes them, for
//      measuring throughput.  The next hop is resolved first, so a host that answers no pings delays the start by
//      the hold time.  Any task.

UdpBlastResult UdpBlast(const minimaltcpip::ip_address &destination, minimaltcpip::udp_port port, size_t length, minstd::chrono::milliseconds duration,
                        minstd::string_view zone = {});

typedef enum class TcpResultCode : uint32_t
{
    SUCCESS = 0,
    TIMED_OUT,          //  waiting here; the connection goes on
    BAD_PORT,
    BAD_DESTINATION,    //  no host can have the address, or it is one of ours
    NO_ROUTE,
    NO_CONNECTION,      //  every connection, or every listener, is in use
    PORT_IN_USE,
    ENDED,              //  the peer has finished, and everything it sent has been read
    REFUSED,            //  a RST answered the SYN
    RESET,
    UNREACHABLE,        //  an ICMP error ended it before it was established
    GAVE_UP,            //  nothing was acknowledged for the stack's R2
    ADDRESS_LOST,       //  its local address went out of use
    CLOSED,             //  aborted or closed here
    NO_MEMORY,
    AMBIGUOUS_LINK,     //  a link-local address with no zone, and several links it could be on
    NOT_RESOLVED,       //  the name has no address, or the lookup failed
} TcpResultCode;

//  A TCP connection for code that can block: each call waits for its completions up to a timeout.  Send() and Receive()
//      don't take the stack's lock, so one task may send while another receives; the other calls take it, from one task
//      at a time.  Destroying it closes the connection.
//
//      TcpStream::ConnectResult stream = TcpStream::Connect({.ip_address_ = server, .port_ = tcp_port(7)}, timeout);
//
//      if (stream && (stream->Send(request, timeout).value_or(0) == request.length()))
//      {
//          (void)stream->Shutdown();
//          ...  stream->Receive(timeout) until ENDED
//      }

class TcpStream
{
public:
    using ConnectResult = minstd::value_result<TcpResultCode, TcpStream>;
    using SendResult = minstd::value_result<TcpResultCode, size_t>;
    using ReceiveResult = minstd::value_result<TcpResultCode, minimaltcpip::byte_view>;

    //  Once the handshake has finished.  On a failure or a timeout the connection is closed.

    static ConnectResult Connect(const minimaltcpip::tcp_endpoint &remote, minstd::chrono::milliseconds timeout, minstd::string_view zone = {});

    //  Resolves 'name', then tries its addresses in the order the lookup gives, each with an equal share of what is left
    //      of 'timeout'.  A failure is the last address's.

    static ConnectResult Connect(minstd::string_view name, minimaltcpip::tcp_port port, minstd::chrono::milliseconds timeout);

    TcpStream(TcpStream &&) noexcept = default;
    TcpStream &operator=(TcpStream &&) = delete;
    ~TcpStream();

    //  Queues 'data', waiting for room: how much went before the timeout or the end of the connection, which fails
    //      only if none did.

    SendResult Send(minimaltcpip::byte_view data, minstd::chrono::milliseconds timeout);

    //  The oldest bytes received, waiting for some; ENDED once the peer has finished and all it sent has been read.  They
    //      lie in the connection's own buffer: copy what must outlive the next Receive() or the stream.

    ReceiveResult Receive(minstd::chrono::milliseconds timeout);

    //  A FIN after what is queued.  Reading goes on.

    TcpResultCode Shutdown();

    //  Waits until both ends have finished and everything sent has been acknowledged.

    TcpResultCode AwaitClose(minstd::chrono::milliseconds timeout);

    void Abort();

    minimaltcpip::tcp_status Status() const;

private:
    explicit TcpStream(minimaltcpip::tcp_connection &&connection)
        : connection_(minstd::move(connection))
    {
    }

    minimaltcpip::tcp_connection connection_;
};

constexpr size_t TCP_EXCHANGE_REPLY = 4096;

using TcpReply = minimaltcpip::byte_buffer<TCP_EXCHANGE_REPLY>;
using TcpReplyResult = minstd::pointer_result<TcpResultCode, TcpReply>;

//  Connects to 'remote', sends 'request', finishes, and reads until the peer finishes too: what came back, up to
//      TCP_EXCHANGE_REPLY bytes, in memory from 'resource'.  All within 'timeout'.  Any task.

TcpReplyResult TcpExchange(const minimaltcpip::tcp_endpoint &remote, minimaltcpip::byte_view request, minstd::chrono::milliseconds timeout,
                           minstd::pmr::memory_resource &resource, minstd::string_view zone = {});

//  The same with the connection Connect() makes by name.

TcpReplyResult TcpExchange(minstd::string_view name, minimaltcpip::tcp_port port, minimaltcpip::byte_view request,
                           minstd::chrono::milliseconds timeout, minstd::pmr::memory_resource &resource);

struct TcpTransferResult
{
    TcpResultCode state_;           //  SUCCESS once it ran and every connection closed cleanly
    uint32_t connections_;
    uint64_t bytes_;                //  acknowledged by the peer, or read
    uint64_t elapsed_us_;
};

//  Sends to 'remote' for 'duration', as fast as the connection takes it, then finishes and waits for everything to be
//      acknowledged, for measuring throughput.  Any task.

TcpTransferResult TcpBlast(const minimaltcpip::tcp_endpoint &remote, minstd::chrono::milliseconds duration, minstd::string_view zone = {});

//  Listens on 'port' for 'duration', reading and dropping what each connection sends, up to MAX_SINK_CONNECTIONS at a
//      time.  Any task.

constexpr uint32_t MAX_SINK_CONNECTIONS = 4;

TcpTransferResult TcpSink(minimaltcpip::tcp_port port, minstd::chrono::milliseconds duration);

//  The stack's clock, the physical timer's: what its deadlines and lease times count on.

minimaltcpip::stack_time StackNow();

minstd::string_view ToString(NetworkResult result);
minstd::string_view ToString(UdpResultCode result);
minstd::string_view ToString(TcpResultCode result);

//  What became of a name: "timed out" while its lookup is still WAITING.

minstd::string_view ToString(const ResolveResult &result);

//  How a ping ended, or why it couldn't start.

minstd::string_view ToString(const PingResult &result);
