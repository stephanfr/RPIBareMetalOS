// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/dhcp.h"

#include <string.h>

#include "net/net_bytes.h"

namespace
{
    constexpr uint32_t MAGIC_COOKIE = 0x63825363;
    constexpr uint8_t HARDWARE_ETHERNET = 1;
    constexpr size_t CHADDR_OFFSET = 28;
    constexpr size_t COOKIE_OFFSET = DHCP_FIXED_SIZE;
    constexpr size_t OPTIONS_OFFSET = DHCP_MIN_MESSAGE;
    constexpr size_t MIN_SENT = 300;            //  BOOTP relays drop anything shorter (RFC 1542)

    constexpr uint8_t OPTION_PAD = 0;
    constexpr uint8_t OPTION_SUBNET_MASK = 1;
    constexpr uint8_t OPTION_ROUTER = 3;
    constexpr uint8_t OPTION_DNS_SERVER = 6;
    constexpr uint8_t OPTION_REQUESTED_ADDRESS = 50;
    constexpr uint8_t OPTION_LEASE_TIME = 51;
    constexpr uint8_t OPTION_MESSAGE_TYPE = 53;
    constexpr uint8_t OPTION_SERVER_IDENTIFIER = 54;
    constexpr uint8_t OPTION_PARAMETER_LIST = 55;
    constexpr uint8_t OPTION_RENEWAL_TIME = 58;
    constexpr uint8_t OPTION_REBINDING_TIME = 59;
    constexpr uint8_t OPTION_CLIENT_IDENTIFIER = 61;
    constexpr uint8_t OPTION_END = 255;

    const uint8_t WANTED_PARAMETERS[] = {OPTION_SUBNET_MASK, OPTION_ROUTER, OPTION_DNS_SERVER, OPTION_LEASE_TIME,
                                         OPTION_RENEWAL_TIME, OPTION_REBINDING_TIME};

    bool IsUsable(IPv4Address address)
    {
        return !address.IsUnspecified() && !address.IsBroadcast() && !address.IsMulticast();
    }

    //  RFC 1122's default when a server sends no mask.

    uint32_t ClassfulPrefix(IPv4Address address)
    {
        const uint32_t first = address.Value() >> 24;

        return (first < 128) ? 8 : (first < 192) ? 16 : 24;
    }

    uint8_t *PutOption(uint8_t *at, uint8_t code, const uint8_t *value, uint8_t length)
    {
        at[0] = code;
        at[1] = length;
        memcpy(at + 2, value, length);

        return at + 2 + length;
    }

    uint8_t *PutAddress(uint8_t *at, uint8_t code, IPv4Address address)
    {
        uint8_t value[4];

        address.Store(value);

        return PutOption(at, code, value, sizeof(value));
    }

    uint8_t *PutSeconds(uint8_t *at, uint8_t code, uint32_t seconds)
    {
        uint8_t value[4];

        StoreBE32(value, seconds);

        return PutOption(at, code, value, sizeof(value));
    }
} // namespace

bool ParseDhcpMessage(const uint8_t *data, size_t length, DhcpMessage &message)
{
    if ((length < DHCP_MIN_MESSAGE) || (data[1] != HARDWARE_ETHERNET) || (data[2] != MACAddress::MAC_ADDRESS_LENGTH) ||
        (LoadBE32(data + COOKIE_OFFSET) != MAGIC_COOKIE))
    {
        return false;
    }

    message = DhcpMessage();
    message.op = data[0];
    message.xid = LoadBE32(data + 4);
    message.flags = LoadBE16(data + 10);
    message.client_address = IPv4Address::Load(data + 12);
    message.your_address = IPv4Address::Load(data + 16);
    message.client_hardware = MACAddress(data + CHADDR_OFFSET);

    //  The first instance of each option counts.

    bool seen_mask = false;
    bool seen_router = false;
    bool seen_dns = false;
    bool seen_server = false;
    bool seen_requested = false;
    bool seen_lease = false;
    bool seen_renewal = false;
    bool seen_rebinding = false;

    for (size_t offset = OPTIONS_OFFSET; offset < length;)
    {
        const uint8_t code = data[offset];

        if (code == OPTION_PAD)
        {
            offset++;
            continue;
        }

        if (code == OPTION_END)
        {
            break;
        }

        if ((offset + 2 > length) || (offset + 2 + data[offset + 1] > length))
        {
            return false;
        }

        const uint8_t option_length = data[offset + 1];
        const uint8_t *value = data + offset + 2;

        switch (code)
        {
        case OPTION_MESSAGE_TYPE:
            if ((option_length == 1) && (message.type == DhcpMessageType::NONE) && (value[0] >= 1) && (value[0] <= 8))
            {
                message.type = static_cast<DhcpMessageType>(value[0]);
            }
            break;

#define TAKE_ADDRESS(flag, field, exact)                                                       \
    if ((exact ? (option_length == 4) : ((option_length >= 4) && (option_length % 4 == 0))) && !flag) \
    {                                                                                          \
        field = IPv4Address::Load(value);                                                      \
        flag = true;                                                                           \
    }                                                                                          \
    break;

#define TAKE_SECONDS(flag, field)             \
    if ((option_length == 4) && !flag)        \
    {                                         \
        field = LoadBE32(value);              \
        flag = true;                          \
    }                                         \
    break;

        case OPTION_SUBNET_MASK:
            TAKE_ADDRESS(seen_mask, message.subnet_mask, true)
        case OPTION_ROUTER:
            TAKE_ADDRESS(seen_router, message.router, false)
        case OPTION_DNS_SERVER:
            TAKE_ADDRESS(seen_dns, message.dns_server, false)
        case OPTION_SERVER_IDENTIFIER:
            TAKE_ADDRESS(seen_server, message.server_identifier, true)
        case OPTION_REQUESTED_ADDRESS:
            TAKE_ADDRESS(seen_requested, message.requested_address, true)
        case OPTION_LEASE_TIME:
            TAKE_SECONDS(seen_lease, message.lease_seconds)
        case OPTION_RENEWAL_TIME:
            TAKE_SECONDS(seen_renewal, message.renewal_seconds)
        case OPTION_REBINDING_TIME:
            TAKE_SECONDS(seen_rebinding, message.rebinding_seconds)

#undef TAKE_ADDRESS
#undef TAKE_SECONDS

        default:
            break;
        }

        offset += 2 + option_length;
    }

    return message.type != DhcpMessageType::NONE;
}

size_t WriteDhcpMessage(uint8_t *data, const DhcpMessage &message)
{
    memset(data, 0, MIN_SENT);

    data[0] = message.op;
    data[1] = HARDWARE_ETHERNET;
    data[2] = MACAddress::MAC_ADDRESS_LENGTH;
    StoreBE32(data + 4, message.xid);
    StoreBE16(data + 10, message.flags);
    message.client_address.Store(data + 12);
    message.your_address.Store(data + 16);
    memcpy(data + CHADDR_OFFSET, message.client_hardware.Bytes(), MACAddress::MAC_ADDRESS_LENGTH);
    StoreBE32(data + COOKIE_OFFSET, MAGIC_COOKIE);

    uint8_t *at = data + OPTIONS_OFFSET;
    const uint8_t type = static_cast<uint8_t>(message.type);

    at = PutOption(at, OPTION_MESSAGE_TYPE, &type, 1);

    if ((message.type == DhcpMessageType::DISCOVER) || (message.type == DhcpMessageType::REQUEST))
    {
        uint8_t identifier[1 + MACAddress::MAC_ADDRESS_LENGTH] = {HARDWARE_ETHERNET};

        memcpy(identifier + 1, message.client_hardware.Bytes(), MACAddress::MAC_ADDRESS_LENGTH);

        at = PutOption(at, OPTION_CLIENT_IDENTIFIER, identifier, sizeof(identifier));
        at = PutOption(at, OPTION_PARAMETER_LIST, WANTED_PARAMETERS, sizeof(WANTED_PARAMETERS));
    }

    if (!message.requested_address.IsUnspecified())
    {
        at = PutAddress(at, OPTION_REQUESTED_ADDRESS, message.requested_address);
    }

    if (!message.server_identifier.IsUnspecified())
    {
        at = PutAddress(at, OPTION_SERVER_IDENTIFIER, message.server_identifier);
    }

    if (!message.subnet_mask.IsUnspecified())
    {
        at = PutAddress(at, OPTION_SUBNET_MASK, message.subnet_mask);
    }

    if (!message.router.IsUnspecified())
    {
        at = PutAddress(at, OPTION_ROUTER, message.router);
    }

    if (!message.dns_server.IsUnspecified())
    {
        at = PutAddress(at, OPTION_DNS_SERVER, message.dns_server);
    }

    if (message.lease_seconds != 0)
    {
        at = PutSeconds(at, OPTION_LEASE_TIME, message.lease_seconds);
    }

    if (message.renewal_seconds != 0)
    {
        at = PutSeconds(at, OPTION_RENEWAL_TIME, message.renewal_seconds);
    }

    if (message.rebinding_seconds != 0)
    {
        at = PutSeconds(at, OPTION_REBINDING_TIME, message.rebinding_seconds);
    }

    *at++ = OPTION_END;

    const size_t length = static_cast<size_t>(at - data);

    return (length < MIN_SENT) ? MIN_SENT : length;
}

uint32_t PrefixLengthOf(IPv4Address netmask)
{
    uint32_t prefix = 0;

    while ((prefix < 32) && ((netmask.Value() & (0x80000000U >> prefix)) != 0))
    {
        prefix++;
    }

    return ((prefix >= 1) && (prefix <= 30) && (netmask == IPv4Address::Netmask(prefix))) ? prefix : 0;
}

uint64_t DhcpClient::Random()
{
    //  xorshift64*

    random_ ^= random_ >> 12;
    random_ ^= random_ << 25;
    random_ ^= random_ >> 27;

    return random_ * 2685821657736338717ULL;
}

//  RFC 2131's exponential backoff, randomised by up to a second either way.

void DhcpClient::NextRetry(uint64_t now_ms)
{
    const uint64_t jitter = Random() % (2 * RETRY_JITTER_MS + 1);

    deadline_ms_ = now_ms + retry_ms_ + jitter - RETRY_JITTER_MS;
    retry_ms_ = (retry_ms_ * 2 < MAX_RETRY_MS) ? retry_ms_ * 2 : MAX_RETRY_MS;
}

void DhcpClient::Send(DhcpMessageType type, IPv4Address client_address, IPv4Address requested, IPv4Address server, bool broadcast,
                      IPv4Address source, IPv4Address destination, DhcpSender &sender)
{
    DhcpMessage message;
    uint8_t buffer[DHCP_MAX_MESSAGE];

    message.op = DHCP_BOOTREQUEST;
    message.xid = xid_;
    message.flags = broadcast ? DHCP_FLAG_BROADCAST : 0;
    message.client_address = client_address;
    message.client_hardware = hardware_;
    message.type = type;
    message.requested_address = requested;
    message.server_identifier = server;

    sender.SendDhcp(buffer, WriteDhcpMessage(buffer, message), source, destination);
}

void DhcpClient::Start(const MACAddress &hardware, uint64_t seed, uint64_t now_ms, DhcpSender &sender)
{
    hardware_ = hardware;
    random_ = (seed != 0) ? seed : 0x9E3779B97F4A7C15ULL;
    lease_ = Lease();
    statistics_ = Statistics();

    BeginSelecting(now_ms, sender);
}

void DhcpClient::Release(DhcpSender &sender)
{
    if (HasLease())
    {
        xid_ = static_cast<uint32_t>(Random());
        Send(DhcpMessageType::RELEASE, lease_.address, IPv4Address(), lease_.server, false, lease_.address, lease_.server, sender);
        statistics_.releases++;
    }

    Stop();
}

void DhcpClient::Stop()
{
    state_ = State::STOPPED;
    lease_ = Lease();
    deadline_ms_ = NO_DEADLINE;
}

void DhcpClient::BeginSelecting(uint64_t now_ms, DhcpSender &sender)
{
    state_ = State::SELECTING;
    xid_ = static_cast<uint32_t>(Random());
    retry_ms_ = FIRST_RETRY_MS;
    offered_ = IPv4Address();
    offer_server_ = IPv4Address();

    SendDiscover(now_ms, sender);
}

void DhcpClient::SendDiscover(uint64_t now_ms, DhcpSender &sender)
{
    Send(DhcpMessageType::DISCOVER, IPv4Address(), IPv4Address(), IPv4Address(), true, IPv4Address(), IPv4Address::Broadcast(), sender);
    statistics_.discovers++;
    NextRetry(now_ms);
}

void DhcpClient::SendRequest(uint64_t now_ms, DhcpSender &sender)
{
    Send(DhcpMessageType::REQUEST, IPv4Address(), offered_, offer_server_, true, IPv4Address(), IPv4Address::Broadcast(), sender);
    requests_sent_++;
    statistics_.requests++;
    NextRetry(now_ms);
}

//  RENEWING asks the server that granted the lease, REBINDING any server.  Each retries at half the time left to its
//      limit, but not more often than once a minute (RFC 2131 4.4.5).

void DhcpClient::SendRenewal(uint64_t now_ms, DhcpSender &sender)
{
    const bool rebinding = (state_ == State::REBINDING);
    const uint64_t limit = rebinding ? lease_.expires_ms : lease_.rebind_ms;
    const uint64_t half = (limit > now_ms) ? (limit - now_ms) / 2 : 0;

    Send(DhcpMessageType::REQUEST, lease_.address, IPv4Address(), IPv4Address(), false, lease_.address,
         rebinding ? IPv4Address::Broadcast() : lease_.server, sender);
    statistics_.requests++;

    deadline_ms_ = (half >= MIN_RENEW_RETRY_MS) ? now_ms + half : limit;
}

bool DhcpClient::Accept(const DhcpMessage &message, uint64_t now_ms)
{
    const IPv4Address address = message.your_address;

    if (!IsUsable(address) || (message.lease_seconds == 0))
    {
        return false;
    }

    uint32_t prefix = message.subnet_mask.IsUnspecified() ? 0 : PrefixLengthOf(message.subnet_mask);

    prefix = (prefix != 0) ? prefix : ClassfulPrefix(address);

    if (address == address.SubnetBroadcast(prefix))
    {
        return false;
    }

    Lease lease;

    lease.address = address;
    lease.prefix_length = prefix;
    lease.gateway = (IsUsable(message.router) && message.router.InSubnet(address, prefix) && !(message.router == address)) ? message.router
                                                                                                                          : IPv4Address();
    lease.dns_server = IsUsable(message.dns_server) ? message.dns_server : IPv4Address();
    lease.server = !message.server_identifier.IsUnspecified() ? message.server_identifier
                   : (state_ == State::REQUESTING)          ? offer_server_
                                                            : lease_.server;
    lease.lease_seconds = message.lease_seconds;
    lease.acquired_ms = now_ms;

    if (message.lease_seconds == DHCP_INFINITE_LEASE)
    {
        lease.renew_ms = NO_DEADLINE;
        lease.rebind_ms = NO_DEADLINE;
        lease.expires_ms = NO_DEADLINE;
    }
    else
    {
        const uint64_t lease_ms = static_cast<uint64_t>(message.lease_seconds) * 1000;
        uint64_t renew_ms = static_cast<uint64_t>(message.renewal_seconds) * 1000;
        uint64_t rebind_ms = static_cast<uint64_t>(message.rebinding_seconds) * 1000;

        //  The defaults are RFC 2131's: half the lease, and seven eighths.

        if ((renew_ms == 0) || (rebind_ms == 0) || (renew_ms >= rebind_ms) || (rebind_ms > lease_ms))
        {
            renew_ms = lease_ms / 2;
            rebind_ms = lease_ms * 7 / 8;
        }

        lease.renew_ms = now_ms + renew_ms;
        lease.rebind_ms = now_ms + rebind_ms;
        lease.expires_ms = now_ms + lease_ms;
    }

    lease_ = lease;
    state_ = State::BOUND;
    deadline_ms_ = lease_.renew_ms;

    return true;
}

DhcpClient::Event DhcpClient::Lose(uint64_t now_ms, DhcpSender &sender)
{
    statistics_.losses++;
    lease_ = Lease();
    BeginSelecting(now_ms, sender);

    return Event::LOST;
}

DhcpClient::Event DhcpClient::Input(const DhcpMessage &message, uint64_t now_ms, DhcpSender &sender)
{
    if (state_ == State::STOPPED)
    {
        return Event::NONE;
    }

    if ((message.op != DHCP_BOOTREPLY) || (message.xid != xid_) || (message.client_hardware != hardware_) || (state_ == State::BOUND))
    {
        statistics_.ignored++;
        return Event::NONE;
    }

    const bool from_offer_server = message.server_identifier.IsUnspecified() || (message.server_identifier == offer_server_);

    switch (state_)
    {
    case State::SELECTING:
        if ((message.type == DhcpMessageType::OFFER) && IsUsable(message.your_address) && !message.server_identifier.IsUnspecified())
        {
            statistics_.offers++;
            offered_ = message.your_address;
            offer_server_ = message.server_identifier;
            state_ = State::REQUESTING;
            requests_sent_ = 0;
            retry_ms_ = FIRST_RETRY_MS;
            SendRequest(now_ms, sender);
            return Event::NONE;
        }
        break;

    case State::REQUESTING:
        if ((message.type == DhcpMessageType::ACK) && (message.your_address == offered_) && from_offer_server && Accept(message, now_ms))
        {
            statistics_.acks++;
            statistics_.leases++;
            return Event::LEASED;
        }

        if ((message.type == DhcpMessageType::NAK) && from_offer_server)
        {
            statistics_.naks++;
            BeginSelecting(now_ms, sender);
            return Event::NONE;
        }
        break;

    case State::RENEWING:
    case State::REBINDING:
    {
        const IPv4Address previous = lease_.address;

        if ((message.type == DhcpMessageType::ACK) && Accept(message, now_ms))
        {
            statistics_.acks++;

            if (lease_.address == previous)
            {
                statistics_.renewals++;
                return Event::RENEWED;
            }

            statistics_.leases++;
            return Event::LEASED;
        }

        if (message.type == DhcpMessageType::NAK)
        {
            statistics_.naks++;
            return Lose(now_ms, sender);
        }
        break;
    }

    default:
        break;
    }

    statistics_.ignored++;
    return Event::NONE;
}

DhcpClient::Event DhcpClient::Poll(uint64_t now_ms, DhcpSender &sender)
{
    if ((state_ == State::STOPPED) || (now_ms < deadline_ms_))
    {
        return Event::NONE;
    }

    switch (state_)
    {
    case State::SELECTING:
        SendDiscover(now_ms, sender);
        break;

    case State::REQUESTING:
        if (requests_sent_ >= MAX_REQUESTS)
        {
            BeginSelecting(now_ms, sender);
        }
        else
        {
            SendRequest(now_ms, sender);
        }
        break;

    case State::BOUND:
    case State::RENEWING:
    case State::REBINDING:
        if (now_ms >= lease_.expires_ms)
        {
            return Lose(now_ms, sender);
        }

        if ((now_ms >= lease_.rebind_ms) && (state_ != State::REBINDING))
        {
            state_ = State::REBINDING;
            xid_ = static_cast<uint32_t>(Random());
        }
        else if (state_ == State::BOUND)
        {
            state_ = State::RENEWING;
            xid_ = static_cast<uint32_t>(Random());
        }

        SendRenewal(now_ms, sender);
        break;

    default:
        break;
    }

    return Event::NONE;
}

const char *ToString(DhcpClient::State state)
{
    switch (state)
    {
    case DhcpClient::State::STOPPED:
        return "stopped";
    case DhcpClient::State::SELECTING:
        return "selecting";
    case DhcpClient::State::REQUESTING:
        return "requesting";
    case DhcpClient::State::BOUND:
        return "bound";
    case DhcpClient::State::RENEWING:
        return "renewing";
    case DhcpClient::State::REBINDING:
        return "rebinding";
    }

    return "unknown";
}
