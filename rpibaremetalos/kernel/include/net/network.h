// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <bytes>
#include <chrono>
#include <inplace_vector>
#include <memory>
#include <memory_resource>
#include <result>
#include <string_view>

#include <minimaltcpip.h>

#include "uapi/network.h"

//  The kernel's network: calls of the network service (net/network_client.h), which has the TCP/IP stack and the NICs' frames.
//      They wait for it, so they are for tasks that can block, and not for the driver manager's, which restarts it.
//
//  What an interface is told to do is kept here, and a service that starts anew is told it again.

//  Once, at boot, after InitializeNetworkClient().

void InitializeNetwork();

//  Once, after the task manager is running: the task that tells a new service each interface's settings.

bool StartNetworkTask();

//  The service's results (uapi/network.h), then the kernel's own.

typedef enum class NetworkResult : int32_t
{
    SUCCESS = NETWORK_SUCCESS,
    WOULD_BLOCK = NETWORK_WOULD_BLOCK, //  the time given for it here has passed; a connection goes on
    BAD_REQUEST = NETWORK_BAD_REQUEST,
    BAD_HANDLE = NETWORK_BAD_HANDLE,
    STALE_HANDLE = NETWORK_STALE_HANDLE, //  the service was restarted
    NOT_PERMITTED = NETWORK_NOT_PERMITTED,
    NO_ROOM = NETWORK_NO_ROOM,
    NO_SUCH_INTERFACE = NETWORK_NO_SUCH_INTERFACE,
    BAD_ADDRESS = NETWORK_BAD_ADDRESS, //  no host can have it, or it is one of ours; or a malformed name
    NO_ROUTE = NETWORK_NO_ROUTE,
    AMBIGUOUS_LINK = NETWORK_AMBIGUOUS_LINK,
    PORT_IN_USE = NETWORK_PORT_IN_USE,
    TOO_LONG = NETWORK_TOO_LONG,
    NOT_SENT = NETWORK_NOT_SENT, //  the interface refused it: its ring was full, or its link down
    ENDED = NETWORK_ENDED,       //  the peer has finished, and everything it sent has been read
    CLOSED = NETWORK_CLOSED,
    REFUSED = NETWORK_REFUSED,
    RESET = NETWORK_RESET,
    UNREACHABLE = NETWORK_UNREACHABLE, //  an ICMP error came back
    TIMED_OUT = NETWORK_TIMED_OUT,     //  a connection's peer acknowledged nothing for too long
    ADDRESS_LOST = NETWORK_ADDRESS_LOST,
    NOT_FOUND = NETWORK_NOT_FOUND,
    NO_SERVER = NETWORK_NO_SERVER, //  no DNS server to ask
    SERVER_FAILED = NETWORK_SERVER_FAILED,
    BUSY = NETWORK_BUSY,
    UNRESOLVED = NETWORK_UNRESOLVED,
    BAD_PREFIX = NETWORK_BAD_PREFIX,
    BAD_GATEWAY = NETWORK_BAD_GATEWAY,
    BAD_DNS_SERVER = NETWORK_BAD_DNS_SERVER,
    MTU_TOO_SMALL = NETWORK_MTU_TOO_SMALL,

    NO_SERVICE = 1, //  the network service isn't running, or didn't answer
    NOT_CONFIGURED,
    NO_MEMORY,
} NetworkResult;

minstd::string_view ToString(NetworkResult result);

template <typename T>
using NetworkValue = minstd::value_result<NetworkResult, T>;

//  The test NIC's interface: its driver runs only while a test wants it.

constexpr minstd::string_view TEST_NIC_INTERFACE_NAME("tnic0");

//  The WiFi chip's, on boards that have one.  Its link is up while a network is joined.

constexpr minstd::string_view WIFI_INTERFACE_NAME("wlan0");

//  The names of the board's interfaces.

minstd::inplace_vector<minstd::string_view, 2> NetworkInterfaceNames();

//  What the service says of an interface, as uapi/network.h describes it: its text ends in a NUL and its counts are within its
//      arrays, but the values are the service's.

NetworkValue<NetworkInterface> GetNetworkInterface(minstd::string_view name);

//  NOT_FOUND if DHCP is off.

NetworkValue<NetworkDhcp> GetDhcpStatus(minstd::string_view name);

NetworkValue<NetworkIpv6Status> GetIpv6Status(minstd::string_view name);

//  Of both families.

using NetworkNeighbours = minstd::inplace_vector<NetworkNeighbour, minimaltcpip::arp_cache::ENTRIES + minimaltcpip::neighbour_cache::ENTRIES>;

NetworkValue<NetworkNeighbours> GetNeighbours(minstd::string_view name);

//  All the stack has, since the service started.

using NetworkCounters = minstd::inplace_vector<NetworkCounter, 128>;

NetworkValue<NetworkCounters> GetNetworkCounters();

//  Keeps the interface's next ARP, unicast IPv4 and IPv6 frames, up to a limit of the service's.

NetworkResult StartTrace(minstd::string_view name);

//  The service's description of one, from 0; NOT_FOUND past the last.

using TraceText = minstd::fixed_string<320>;

NetworkValue<TraceText> GetTracedFrame(minstd::string_view name, uint32_t index);

//  The address is used once ARP finds no other host on it, which GetNetworkInterface() tells.  A configuration that is refused
//      leaves the old one in place.
//
//  With NO_SERVICE, this, StartDhcp() and StartIpv6() have kept the settings, for when there is one.

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const minimaltcpip::network_stack::configuration &configuration);

NetworkResult StartDhcp(minstd::string_view name);

//  IPv6 on the interface, in place of any it had; IPv4 is left as it is.  Without a secret in 'settings', addresses are made from
//      one hashed from the board's serial number and the interface's MAC, so a board keeps its addresses on a network across
//      restarts, and the addresses tell nothing of the MAC.

NetworkResult StartIpv6(minstd::string_view name, const minimaltcpip::ipv6_settings &settings);

//  Sends a DHCPv6 RELEASE if there is a lease.

NetworkResult StopIpv6(minstd::string_view name);

//  Both families.  Gives a DHCP lease back, which takes until ARP has found the server.

NetworkResult DeconfigureNetworkInterface(minstd::string_view name);

//  Whether the interface has settings for IPv4.

bool NetworkInterfaceConfigured(minstd::string_view name);

//  What sends to an address takes a 'zone': the one interface to leave by.  A link-local IPv6 address needs it when more than one
//      interface has IPv6 on, as each link has its own: "fe80::1%wlan0" (RFC 4007 11).  Empty: the service chooses.

struct PingRequest
{
    uint16_t sequence_ = 0;
    uint32_t payload_length_ = 0;
};

struct PingOutcome
{
    NetworkResult result_ = NetworkResult::NO_SERVICE;
    minimaltcpip::ip_address responder_;
    uint8_t error_type_ = 0;        //  of an ICMP error, for UNREACHABLE
    uint8_t error_code_ = 0;
    uint64_t round_trip_us_ = 0;
};

PingOutcome Ping(const minimaltcpip::ip_address &destination, const PingRequest &request, minstd::chrono::milliseconds timeout,
                 minstd::string_view zone = {});

//  A name's addresses, the one to try first in front.

struct LookupOutcome
{
    NetworkResult result_ = NetworkResult::NO_SERVICE;
    minstd::inplace_vector<minimaltcpip::ip_address, 2> addresses_;
    uint64_t queries_ = 0;          //  sent; 0 for an answer from the cache

    minstd::optional<minimaltcpip::ipv4_address> ipv4() const;
};

LookupOutcome Resolve(minstd::string_view name, minstd::chrono::milliseconds timeout);

using UdpPayload = minstd::byte_buffer<minimaltcpip::network_stack::MAX_UDP_PAYLOAD>;

//  One datagram to 'destination':'port' from an ephemeral port, then the payload of the first datagram back from there, or
//      UNREACHABLE for an ICMP error about it.

NetworkValue<UdpPayload> UdpExchange(const minimaltcpip::ip_address &destination, minimaltcpip::udp_port port, minstd::byte_view request,
                                     minstd::chrono::milliseconds timeout, minstd::string_view zone = {});

struct UdpBlastResult
{
    NetworkResult result_;          //  SUCCESS once the blast ran, whatever came back
    uint64_t datagrams_;            //  the interface took
    uint64_t full_waits_;           //  its ring was full, and the datagram was sent again later
    uint64_t elapsed_us_;
};

//  Datagrams of 'length' bytes to 'destination':'port' for 'duration', as fast as the interface takes them, for measuring
//      throughput.  The next hop is resolved first, so a host that answers no pings delays the start.

UdpBlastResult UdpBlast(const minimaltcpip::ip_address &destination, minimaltcpip::udp_port port, size_t length, minstd::chrono::milliseconds duration,
                        minstd::string_view zone = {});

//  A handle of the service's, closed with the object.

class NetworkHandle
{
public:
    NetworkHandle() = default;

    explicit NetworkHandle(uint64_t handle)
        : handle_(handle)
    {
    }

    NetworkHandle(NetworkHandle &&other) noexcept
        : handle_(other.handle_)
    {
        other.handle_ = 0;
    }

    NetworkHandle &operator=(NetworkHandle &&other) noexcept;
    ~NetworkHandle();

    uint64_t Value() const
    {
        return handle_;
    }

private:
    uint64_t handle_ = 0;

    void Close();
};

//  A TCP connection for code that can block: each call waits up to a timeout, then gives WOULD_BLOCK, and the connection goes on.
//      One task may send while another receives.  Destroying it closes the connection.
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
private:
    using Buffer = minstd::array<uint8_t, NETWORK_DATA_SIZE>;

public:
    using ConnectResult = NetworkValue<TcpStream>;
    using SendResult = NetworkValue<size_t>;
    using ReceiveResult = NetworkValue<minstd::byte_view>;

    //  Once the handshake has finished.  On a failure or a timeout the connection is closed.

    static ConnectResult Connect(const minimaltcpip::tcp_endpoint &remote, minstd::chrono::milliseconds timeout, minstd::string_view zone = {});

    //  Resolves 'name', then tries its addresses in the order the lookup gives, each with an equal share of what is left
    //      of 'timeout'.  A failure is the last address's.

    static ConnectResult Connect(minstd::string_view name, minimaltcpip::tcp_port port, minstd::chrono::milliseconds timeout);

    //  Queues 'data', waiting for room: how much went before the timeout or the end of the connection, which fails
    //      only if none did.

    SendResult Send(minstd::byte_view data, minstd::chrono::milliseconds timeout);

    //  The oldest bytes received, waiting for some; ENDED once the peer has finished and all it sent has been read.  They
    //      lie in the stream's own buffer: copy what must outlive the next Receive() or the stream.

    ReceiveResult Receive(minstd::chrono::milliseconds timeout);

    //  A FIN after what is queued.  Reading goes on.

    NetworkResult Shutdown();

    //  Waits until both ends have finished and everything sent has been acknowledged.

    NetworkResult AwaitClose(minstd::chrono::milliseconds timeout);

    void Abort();

private:
    NetworkHandle handle_;
    minstd::unique_ptr<Buffer> received_;

    TcpStream(NetworkHandle &&handle, minstd::unique_ptr<Buffer> &&buffer)
        : handle_(minstd::move(handle)),
          received_(minstd::move(buffer))
    {
    }
};

constexpr size_t TCP_EXCHANGE_REPLY = 4096;

using TcpReply = minstd::byte_buffer<TCP_EXCHANGE_REPLY>;
using TcpReplyResult = minstd::pointer_result<NetworkResult, TcpReply>;

//  Connects to 'remote', sends 'request', finishes, and reads until the peer finishes too: what came back, up to
//      TCP_EXCHANGE_REPLY bytes, in memory from 'resource'.  All within 'timeout'.

TcpReplyResult TcpExchange(const minimaltcpip::tcp_endpoint &remote, minstd::byte_view request, minstd::chrono::milliseconds timeout,
                           minstd::pmr::memory_resource &resource, minstd::string_view zone = {});

//  The same with the connection Connect() makes by name.

TcpReplyResult TcpExchange(minstd::string_view name, minimaltcpip::tcp_port port, minstd::byte_view request,
                           minstd::chrono::milliseconds timeout, minstd::pmr::memory_resource &resource);

struct TcpTransferResult
{
    NetworkResult result_;          //  SUCCESS once it ran and every connection closed cleanly
    uint32_t connections_;
    uint64_t bytes_;                //  acknowledged by the peer, or read
    uint64_t elapsed_us_;
};

//  Sends to 'remote' for 'duration', as fast as the connection takes it, then finishes and waits for everything to be
//      acknowledged, for measuring throughput.

TcpTransferResult TcpBlast(const minimaltcpip::tcp_endpoint &remote, minstd::chrono::milliseconds duration, minstd::string_view zone = {});

//  Listens on 'port' for 'duration', reading and dropping what each connection sends, up to MAX_SINK_CONNECTIONS at a time.

constexpr uint32_t MAX_SINK_CONNECTIONS = 4;

TcpTransferResult TcpSink(minimaltcpip::tcp_port port, minstd::chrono::milliseconds duration);

//  Milliseconds on the physical counter, as the service's times are.

int64_t NetworkNow();
