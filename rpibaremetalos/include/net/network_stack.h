// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/arp.h"
#include "net/dhcp.h"
#include "net/dns.h"
#include "net/ethernet.h"
#include "net/ipv4_address.h"
#include "net/network_interface.h"

//  The IPv4 stack over the configured interfaces: Ethernet, ARP, IPv4, ICMP echo, UDP, a DHCP client per interface
//      and a DNS resolver.  Single-threaded: the caller serialises every call, and gives the time in milliseconds on
//      a monotonic clock.  The kernel's network task drives it (net/network.h); host tests drive it directly.

class NetworkStack
{
public:
    static constexpr uint32_t MAX_BINDINGS = MAX_NETWORK_INTERFACES;
    static constexpr uint32_t MAX_ECHOES = 8;
    static constexpr uint32_t MAX_HELD_FRAMES = 4;
    static constexpr uint64_t HOLD_MS = ArpCache::RETRY_MS * (ArpCache::MAX_REQUESTS + 1);
    static constexpr uint16_t ECHO_IDENTIFIER_BASE = 0x5E00; //  + the echo's slot
    static constexpr size_t MAX_ECHO_PAYLOAD = ETHERNET_MAX_PAYLOAD - 20 - 8;
    static constexpr uint64_t NO_DEADLINE = ArpCache::NO_DEADLINE;

    static constexpr uint32_t MAX_UDP_SOCKETS = 4;
    static constexpr uint32_t UDP_QUEUE_DEPTH = 4;
    static constexpr size_t MAX_UDP_PAYLOAD = ETHERNET_MAX_PAYLOAD - 20 - 8;
    static constexpr uint16_t FIRST_EPHEMERAL_PORT = 49152;

    static constexpr uint32_t MAX_LOOKUPS = 4;
    static constexpr uint64_t DNS_RETRY_MS = 2000;
    static constexpr uint32_t DNS_ATTEMPTS = 3;

    typedef enum class Counter : uint32_t
    {
        FRAMES_RECEIVED = 0,
        FRAMES_NOT_FOR_US,
        UNKNOWN_ETHERTYPES,
        ARP_RECEIVED,
        ARP_MALFORMED,
        ARP_REQUESTS_SENT,
        ARP_REPLIES_SENT,
        ARP_FAILURES,
        IP_RECEIVED,
        IP_MALFORMED,
        IP_FRAGMENTS_DROPPED,
        IP_NOT_FOR_US,
        IP_UNKNOWN_PROTOCOLS,
        IP_SENT,
        IP_NO_ROUTE,
        TRANSMIT_FAILURES,          //  the interface refused a frame: link down, ring full or driver failed
        HELD_FRAMES_DROPPED,        //  waiting for ARP: the pool was full, or the address never resolved
        ICMP_RECEIVED,
        ICMP_MALFORMED,
        ICMP_ECHOES_ANSWERED,
        ICMP_ECHO_REPLIES,          //  that matched an echo of ours
        ICMP_ERRORS_RECEIVED,
        UDP_RECEIVED,
        UDP_MALFORMED,
        UDP_NO_PORT,
        UDP_QUEUE_DROPS,            //  for a socket whose queue was full
        UDP_SENT,
        DHCP_MALFORMED,
        DHCP_LEASES,                //  leases acquired, renewals that moved the address included
        DHCP_RENEWALS,
        DHCP_LEASES_LOST,
        DNS_QUERIES_SENT,           //  retries included
        DNS_RESPONSES,              //  that answered a lookup of ours
        DNS_RESPONSES_IGNORED,      //  malformed, or for no lookup of ours
        DNS_CACHE_HITS,
        COUNT
    } Counter;

    struct Configuration
    {
        IPv4Address address;
        uint32_t prefix_length = 0;
        IPv4Address gateway;        //  unspecified: none
        IPv4Address dns_server;     //  unspecified: none
    };

    typedef enum class EchoState : uint32_t
    {
        FREE = 0,
        WAITING,
        REPLIED,
        UNREACHABLE,                //  an ICMP error answered it
        NO_ROUTE,
        UNRESOLVED,                 //  the next hop never answered ARP
        NOT_SENT,                   //  the interface refused it, or no frame could be held for ARP
    } EchoState;

    struct EchoStatus
    {
        EchoState state = EchoState::FREE;
        IPv4Address destination;
        IPv4Address responder;      //  of the reply or the error
        uint8_t error_type = 0;
        uint8_t error_code = 0;
        uint64_t sent_ms = 0;
        uint64_t answered_ms = 0;
    };

    typedef enum class LookupState : uint32_t
    {
        FREE = 0,
        WAITING,
        RESOLVED,
        NOT_FOUND,                  //  no such name, or no address for it
        SERVER_FAILED,
        TIMED_OUT,                  //  no answer after DNS_ATTEMPTS queries
        NO_SERVER,                  //  no configured interface names a DNS server
        BAD_NAME,
    } LookupState;

    struct LookupStatus
    {
        LookupState state = LookupState::FREE;
        IPv4Address address;
        bool cached = false;
        uint32_t queries = 0;
    };

    struct DhcpStatus
    {
        DhcpClient::State state = DhcpClient::State::STOPPED;
        DhcpClient::Lease lease;
        DhcpClient::Statistics statistics;
    };

    NetworkStack();

    NetworkStack(const NetworkStack &) = delete;
    NetworkStack &operator=(const NetworkStack &) = delete;

    //  The DHCP transaction ids, the resolver's query ids and the ephemeral ports come from this.

    void Seed(uint64_t seed);

    //  Configures an interface, or reconfigures it with an empty ARP cache, stopping any DHCP client on it.  False
    //      for a full table, an address that is unspecified, broadcast or multicast, a prefix outside 1-30, or a
    //      gateway or DNS server that isn't unicast.

    bool Bind(NetworkInterface &interface, const Configuration &configuration);

    //  Binds the interface with no address and starts its DHCP client; the configuration follows the lease.

    bool StartDhcp(NetworkInterface &interface, uint64_t now_ms);

    //  Releases a DHCP lease, then forgets the interface.

    bool Unbind(NetworkInterface &interface);

    //  An interface whose DHCP client has no lease yet is bound with an unspecified address.

    bool Configured(const NetworkInterface &interface, Configuration &configuration) const;
    bool Dhcp(const NetworkInterface &interface, DhcpStatus &status) const;
    NetworkInterface *BoundInterface(uint32_t index) const;
    const ArpCache *Neighbours(const NetworkInterface &interface) const;

    void Input(NetworkInterface &interface, const uint8_t *frame, size_t length, uint64_t now_ms);

    //  Timers: ARP retries and expiry, held frames, DHCP and DNS retries and leases.

    void Poll(uint64_t now_ms);
    uint64_t NextDeadline() const;

    //  Sends an echo request; its slot, or -1 if every slot is in use.  The slot keeps the outcome until
    //      FinishEcho().

    int32_t StartEcho(IPv4Address destination, uint16_t sequence, size_t payload_length, uint64_t now_ms);
    EchoStatus Echo(int32_t slot) const;
    void FinishEcho(int32_t slot);

    //  Resolves a name through the cache, or the DNS server of the first configured interface that has one; its
    //      slot, or -1 if every slot is in use.  A lookup the cache or a bad name settles is done at once.

    int32_t StartLookup(const char *name, uint64_t now_ms);
    LookupStatus Lookup(int32_t slot) const;
    void FinishLookup(int32_t slot);

    //  Kernel UDP endpoints.  OpenUdp(0) takes an ephemeral port; -1 if the port is taken or every socket is.  A
    //      socket queues up to UDP_QUEUE_DEPTH datagrams and drops the rest.

    int32_t OpenUdp(uint16_t port);
    void CloseUdp(int32_t socket);
    uint16_t UdpPort(int32_t socket) const;
    bool SendUdp(int32_t socket, IPv4Address destination, uint16_t port, const uint8_t *data, size_t length, uint64_t now_ms);
    bool ReceiveUdp(int32_t socket, uint8_t *data, size_t capacity, size_t &length, IPv4Address &source, uint16_t &port);

    //  Advances whenever an echo or a lookup settles, a socket gets a datagram, or a DHCP lease changes.

    uint32_t Completions() const
    {
        return __atomic_load_n(&completions_, __ATOMIC_ACQUIRE);
    }

    uint64_t Count(Counter counter) const
    {
        return __atomic_load_n(&counters_[static_cast<uint32_t>(counter)], __ATOMIC_RELAXED);
    }

private:
    struct Binding
    {
        NetworkInterface *interface = nullptr;
        Configuration configuration;
        ArpCache neighbours;
        DhcpClient dhcp;
    };

    struct HeldFrame
    {
        bool used = false;
        uint32_t binding = 0;
        IPv4Address next_hop;
        uint64_t expires_ms = 0;
        int32_t echo = -1;
        size_t length = 0;
        uint8_t frame[ETHERNET_MAX_FRAME];
    };

    struct EchoSlot
    {
        EchoStatus status;
        uint16_t sequence = 0;
        size_t payload_length = 0;
    };

    struct LookupSlot
    {
        LookupStatus status;
        char name[DNS_NAME_BUFFER_SIZE];
        IPv4Address server;
        uint16_t id = 0;
        uint16_t port = 0;
        uint64_t deadline_ms = 0;
    };

    struct QueuedDatagram
    {
        IPv4Address source;
        uint16_t port = 0;
        size_t length = 0;
        uint8_t data[MAX_UDP_PAYLOAD];
    };

    struct UdpSocket
    {
        bool open = false;
        uint16_t port = 0;
        uint32_t head = 0;
        uint32_t count = 0;
        QueuedDatagram queue[UDP_QUEUE_DEPTH];
    };

    //  What a binding's DHCP client sends goes out on that binding.

    class BindingDhcpSender : public DhcpSender
    {
    public:
        BindingDhcpSender(NetworkStack &stack, uint32_t binding, uint64_t now_ms)
            : stack_(stack), binding_(binding), now_ms_(now_ms)
        {
        }

        void SendDhcp(const uint8_t *message, size_t length, IPv4Address source, IPv4Address destination) override;

    private:
        NetworkStack &stack_;
        uint32_t binding_;
        uint64_t now_ms_;
    };

    Binding bindings_[MAX_BINDINGS];
    HeldFrame held_[MAX_HELD_FRAMES];
    EchoSlot echoes_[MAX_ECHOES];
    LookupSlot lookups_[MAX_LOOKUPS];
    UdpSocket sockets_[MAX_UDP_SOCKETS];
    DnsCache dns_cache_;
    uint64_t counters_[static_cast<uint32_t>(Counter::COUNT)] = {};
    uint32_t completions_ = 0;
    uint16_t next_identification_ = 1;
    uint64_t random_ = 0x9E3779B97F4A7C15ULL;
    uint8_t frame_[ETHERNET_MAX_FRAME];     //  being built for transmit

    void Increment(Counter counter)
    {
        __atomic_store_n(&counters_[static_cast<uint32_t>(counter)], counters_[static_cast<uint32_t>(counter)] + 1, __ATOMIC_RELAXED);
    }

    void Complete()
    {
        __atomic_store_n(&completions_, completions_ + 1, __ATOMIC_RELEASE);
    }

    uint64_t Random();

    Binding *Find(const NetworkInterface &interface);
    const Binding *Find(const NetworkInterface &interface) const;
    Binding *Claim(NetworkInterface &interface);
    bool IsOurs(const Binding &binding, IPv4Address destination) const;
    bool Route(IPv4Address destination, uint32_t &binding, IPv4Address &next_hop) const;
    bool PortInUse(uint16_t port) const;
    uint16_t EphemeralPort();

    void InputArp(uint32_t binding, const uint8_t *data, size_t length, uint64_t now_ms);
    void InputIPv4(uint32_t binding, const uint8_t *data, size_t length, uint64_t now_ms);
    void InputIcmp(uint32_t binding, const IPv4Address &source, const IPv4Address &destination, const uint8_t *data,
                   size_t length, uint64_t now_ms);
    void InputUdp(uint32_t binding, const IPv4Address &source, const IPv4Address &destination, const uint8_t *data, size_t length,
                  uint64_t now_ms);
    void InputDhcp(uint32_t binding, const uint8_t *data, size_t length, uint64_t now_ms);
    void InputDns(uint32_t lookup, const uint8_t *data, size_t length, uint64_t now_ms);

    //  The IPv4 datagram of 'payload_length' bytes whose payload the caller wrote at frame_ + 34, routed from the
    //      binding's address.

    void SendIPv4(uint8_t protocol, IPv4Address destination, size_t payload_length, uint64_t now_ms, int32_t echo);

    //  The same, out of 'binding' to 'next_hop' from 'source': for DHCP's broadcasts, which have no route.

    void SendIPv4Via(uint32_t binding, IPv4Address next_hop, uint8_t protocol, IPv4Address source, IPv4Address destination,
                     size_t payload_length, uint64_t now_ms, int32_t echo);

    //  The UDP datagram whose payload the caller wrote at frame_ + 42; false with no route.

    bool SendUdpFrame(uint16_t source_port, IPv4Address destination, uint16_t destination_port, size_t payload_length, uint64_t now_ms);

    void SendFrame(uint32_t binding, const MACAddress &destination, uint8_t *frame, size_t length, int32_t echo);
    void SendArp(uint32_t binding, uint16_t operation, const MACAddress &target_hardware, IPv4Address target);
    void Hold(uint32_t binding, IPv4Address next_hop, const uint8_t *frame, size_t length, uint64_t now_ms, int32_t echo);
    void Release(uint32_t binding, IPv4Address next_hop, const MACAddress &hardware);
    void DropHeld(uint32_t binding, IPv4Address next_hop, EchoState echo_state);
    void DropAllHeld(uint32_t binding);

    void ApplyDhcp(uint32_t binding, DhcpClient::Event event);
    void SendQuery(uint32_t lookup, uint64_t now_ms);
    void CompleteLookup(uint32_t lookup, LookupState state);
    void CompleteEcho(int32_t echo, EchoState state);
};

const char *ToString(NetworkStack::EchoState state);
const char *ToString(NetworkStack::LookupState state);
const char *ToString(NetworkStack::Counter counter);
