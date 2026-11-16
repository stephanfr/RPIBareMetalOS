// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ipv4_address.h"
#include "utility/mac_address.h"

//  DHCP for IPv4 (RFC 2131, options from RFC 2132): its messages, and a client's state machine.

constexpr uint16_t DHCP_SERVER_PORT = 67;
constexpr uint16_t DHCP_CLIENT_PORT = 68;

constexpr size_t DHCP_FIXED_SIZE = 236;
constexpr size_t DHCP_MIN_MESSAGE = DHCP_FIXED_SIZE + 4;   //  the fixed fields and the magic cookie
constexpr size_t DHCP_MAX_MESSAGE = 548;                    //  what every host must take: 576 less the IP and UDP headers

constexpr uint8_t DHCP_BOOTREQUEST = 1;
constexpr uint8_t DHCP_BOOTREPLY = 2;
constexpr uint16_t DHCP_FLAG_BROADCAST = 0x8000;
constexpr uint32_t DHCP_INFINITE_LEASE = 0xFFFFFFFFU;

typedef enum class DhcpMessageType : uint8_t
{
    NONE = 0,
    DISCOVER = 1,
    OFFER,
    REQUEST,
    DECLINE,
    ACK,
    NAK,
    RELEASE,
    INFORM,
} DhcpMessageType;

//  The fields this client uses.  An option that is absent reads as 0 or the unspecified address.

struct DhcpMessage
{
    uint8_t op = 0;
    uint32_t xid = 0;
    uint16_t flags = 0;
    IPv4Address client_address;         //  ciaddr
    IPv4Address your_address;           //  yiaddr
    MACAddress client_hardware;         //  chaddr
    DhcpMessageType type = DhcpMessageType::NONE;
    IPv4Address server_identifier;
    IPv4Address requested_address;
    IPv4Address subnet_mask;
    IPv4Address router;                 //  the first listed
    IPv4Address dns_server;             //  the first listed
    uint32_t lease_seconds = 0;
    uint32_t renewal_seconds = 0;       //  T1
    uint32_t rebinding_seconds = 0;     //  T2
};

//  False for a message shorter than DHCP_MIN_MESSAGE, without the magic cookie, not for Ethernet, with an option
//      that runs past the end, or without a message type.  Option overload (52) isn't supported: the file and sname
//      fields are never read.

bool ParseDhcpMessage(const uint8_t *data, size_t length, DhcpMessage &message);

//  'message' as at most DHCP_MAX_MESSAGE bytes at 'data'; its length.  Writes each option that is set, and on a
//      DISCOVER or REQUEST the list of parameters this client wants.

size_t WriteDhcpMessage(uint8_t *data, const DhcpMessage &message);

//  The prefix length of a contiguous netmask of 1-30 bits; 0 for anything else.

uint32_t PrefixLengthOf(IPv4Address netmask);

//  A DHCP client for one interface.  Single-threaded, with the time in milliseconds on a monotonic clock, like the
//      stack that owns it.  It sends through a DhcpSender and reports what its lease did.
//
//      client.Start(mac, seed, now, sender);
//      ...  client.Input(message, now, sender)  and  client.Poll(now, sender)  report LEASED, RENEWED or LOST.

class DhcpSender
{
public:
    //  'source' is unspecified while the client has no address; 'destination' is the limited broadcast or a server.

    virtual void SendDhcp(const uint8_t *message, size_t length, IPv4Address source, IPv4Address destination) = 0;

protected:
    ~DhcpSender() = default;
};

class DhcpClient
{
public:
    static constexpr uint64_t FIRST_RETRY_MS = 4000;
    static constexpr uint64_t MAX_RETRY_MS = 64000;
    static constexpr uint64_t RETRY_JITTER_MS = 1000;
    static constexpr uint32_t MAX_REQUESTS = 4;         //  in REQUESTING, before starting again with a DISCOVER
    static constexpr uint64_t MIN_RENEW_RETRY_MS = 60000;
    static constexpr uint64_t NO_DEADLINE = ~0ULL;

    typedef enum class State : uint32_t
    {
        STOPPED = 0,
        SELECTING,
        REQUESTING,
        BOUND,
        RENEWING,
        REBINDING,
    } State;

    typedef enum class Event : uint32_t
    {
        NONE = 0,
        LEASED,         //  a new lease, or a renewal that changed the address
        RENEWED,
        LOST,           //  refused, or expired: the address is no longer ours
    } Event;

    struct Lease
    {
        IPv4Address address;
        uint32_t prefix_length = 0;
        IPv4Address gateway;            //  unspecified: none
        IPv4Address dns_server;         //  unspecified: none
        IPv4Address server;
        uint32_t lease_seconds = 0;
        uint64_t acquired_ms = 0;
        uint64_t renew_ms = 0;          //  T1, NO_DEADLINE for an infinite lease
        uint64_t rebind_ms = 0;         //  T2
        uint64_t expires_ms = 0;
    };

    struct Statistics
    {
        uint32_t discovers = 0;
        uint32_t requests = 0;
        uint32_t offers = 0;
        uint32_t acks = 0;
        uint32_t naks = 0;
        uint32_t ignored = 0;           //  replies to another transaction, or that made no sense in the state
        uint32_t leases = 0;
        uint32_t renewals = 0;
        uint32_t losses = 0;
        uint32_t releases = 0;
    };

    //  Begins with a DISCOVER at once, and counts afresh.  'seed' drives the transaction ids and the retry jitter.

    void Start(const MACAddress &hardware, uint64_t seed, uint64_t now_ms, DhcpSender &sender);

    //  RELEASE to the server if a lease is held, then STOPPED.

    void Release(DhcpSender &sender);

    //  STOPPED, sending nothing.

    void Stop();

    Event Input(const DhcpMessage &message, uint64_t now_ms, DhcpSender &sender);
    Event Poll(uint64_t now_ms, DhcpSender &sender);

    uint64_t NextDeadline() const
    {
        return (state_ == State::STOPPED) ? NO_DEADLINE : deadline_ms_;
    }

    State GetState() const
    {
        return state_;
    }

    bool HasLease() const
    {
        return (state_ == State::BOUND) || (state_ == State::RENEWING) || (state_ == State::REBINDING);
    }

    const Lease &CurrentLease() const
    {
        return lease_;
    }

    const Statistics &Counts() const
    {
        return statistics_;
    }

private:
    State state_ = State::STOPPED;
    MACAddress hardware_;
    uint64_t random_ = 1;
    uint32_t xid_ = 0;
    uint64_t retry_ms_ = FIRST_RETRY_MS;
    uint64_t deadline_ms_ = NO_DEADLINE;
    uint32_t requests_sent_ = 0;
    IPv4Address offered_;
    IPv4Address offer_server_;
    Lease lease_;
    Statistics statistics_;

    uint64_t Random();
    void NextRetry(uint64_t now_ms);

    void BeginSelecting(uint64_t now_ms, DhcpSender &sender);
    void SendDiscover(uint64_t now_ms, DhcpSender &sender);
    void SendRequest(uint64_t now_ms, DhcpSender &sender);
    void SendRenewal(uint64_t now_ms, DhcpSender &sender);

    bool Accept(const DhcpMessage &message, uint64_t now_ms);
    Event Lose(uint64_t now_ms, DhcpSender &sender);
    void Send(DhcpMessageType type, IPv4Address client_address, IPv4Address requested, IPv4Address server, bool broadcast,
              IPv4Address source, IPv4Address destination, DhcpSender &sender);
};

const char *ToString(DhcpClient::State state);
