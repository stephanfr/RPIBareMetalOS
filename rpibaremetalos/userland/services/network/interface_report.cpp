// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "interface_report.h"

#include "net/address_conversion.h"

namespace
{
    using minimaltcpip::arp_cache;
    using minimaltcpip::dhcp_client;
    using minimaltcpip::dhcpv6_client;
    using minimaltcpip::ipv6_addresses;
    using minimaltcpip::ipv6_state;
    using minimaltcpip::neighbour_cache;
    using minimaltcpip::router_list;

    //  Values that go to a client as they are.

    template <typename State>
    constexpr bool Same(State state, uint32_t value)
    {
        return static_cast<uint32_t>(state) == value;
    }

    using Dhcp = dhcp_client::client_state;
    using Dhcpv6 = dhcpv6_client::client_state;
    using Neighbour = neighbour_cache::entry_state;
    using Source = ipv6_addresses::address_source;

    static_assert(Same(Dhcp::STOPPED, NETWORK_DHCP_STOPPED) && Same(Dhcp::SELECTING, NETWORK_DHCP_SELECTING) &&
                  Same(Dhcp::REQUESTING, NETWORK_DHCP_REQUESTING) && Same(Dhcp::REBOOTING, NETWORK_DHCP_REBOOTING) &&
                  Same(Dhcp::CHECKING, NETWORK_DHCP_CHECKING) && Same(Dhcp::BOUND, NETWORK_DHCP_BOUND) &&
                  Same(Dhcp::RENEWING, NETWORK_DHCP_RENEWING) && Same(Dhcp::REBINDING, NETWORK_DHCP_REBINDING));

    static_assert(Same(Dhcpv6::STOPPED, NETWORK_DHCPV6_STOPPED) && Same(Dhcpv6::IDLE, NETWORK_DHCPV6_IDLE) &&
                  Same(Dhcpv6::SOLICITING, NETWORK_DHCPV6_SOLICITING) && Same(Dhcpv6::REQUESTING, NETWORK_DHCPV6_REQUESTING) &&
                  Same(Dhcpv6::BOUND, NETWORK_DHCPV6_BOUND) && Same(Dhcpv6::RENEWING, NETWORK_DHCPV6_RENEWING) &&
                  Same(Dhcpv6::REBINDING, NETWORK_DHCPV6_REBINDING) && Same(Dhcpv6::CONFIRMING, NETWORK_DHCPV6_CONFIRMING) &&
                  Same(Dhcpv6::DECLINING, NETWORK_DHCPV6_DECLINING) && Same(Dhcpv6::INFORMING, NETWORK_DHCPV6_INFORMING) &&
                  Same(Dhcpv6::INFORMED, NETWORK_DHCPV6_INFORMED));

    static_assert(Same(ipv6_state::OFF, NETWORK_REACH_OFF) && Same(ipv6_state::CHECKING, NETWORK_REACH_CHECKING) &&
                  Same(ipv6_state::LINK_LOCAL, NETWORK_REACH_LINK) && Same(ipv6_state::GLOBAL, NETWORK_REACH_GLOBAL) &&
                  Same(ipv6_state::CONFLICT, NETWORK_REACH_CONFLICT));

    static_assert(Same(Neighbour::INCOMPLETE, NETWORK_NEIGHBOUR_RESOLVING) && Same(Neighbour::REACHABLE, NETWORK_NEIGHBOUR_REACHABLE) &&
                  Same(Neighbour::STALE, NETWORK_NEIGHBOUR_STALE) && Same(Neighbour::DELAY, NETWORK_NEIGHBOUR_DELAY) &&
                  Same(Neighbour::PROBE, NETWORK_NEIGHBOUR_PROBE));

    static_assert(Same(Source::LINK_LOCAL, NETWORK_SOURCE_LINK_LOCAL) && Same(Source::STATIC, NETWORK_SOURCE_STATIC) &&
                  Same(Source::SLAAC, NETWORK_SOURCE_SLAAC) && Same(Source::DHCPV6, NETWORK_SOURCE_DHCPV6));

    static_assert((ipv6_addresses::ENTRIES <= NETWORK_INTERFACE_ADDRESSES) && (router_list::ROUTERS <= NETWORK_IPV6_ROUTERS));

    int64_t TimeOf(minimaltcpip::stack_time time)
    {
        static_assert(minimaltcpip::NO_DEADLINE.time_since_epoch().count() == NETWORK_NEVER);

        return time.time_since_epoch().count();
    }
} // namespace

uint32_t AddressStateOf(minimaltcpip::address_state state)
{
    using State = minimaltcpip::address_state;

    switch (state)
    {
    case State::CHECKING:
        return NETWORK_ADDRESS_CHECKING;
    case State::IN_USE:
        return NETWORK_ADDRESS_IN_USE;
    case State::CONFLICT:
        return NETWORK_ADDRESS_CONFLICT;
    case State::NONE:
        break;
    }

    return NETWORK_ADDRESS_NONE;
}

uint32_t AddressStateOf(const ipv6_addresses::entry &entry)
{
    using State = ipv6_addresses::address_state;

    return entry.is_usable() ? NETWORK_ADDRESS_IN_USE : (entry.state_ == State::DUPLICATE) ? NETWORK_ADDRESS_CONFLICT : NETWORK_ADDRESS_CHECKING;
}

NetworkDhcp ReportOf(const minimaltcpip::dhcp_status &status)
{
    const dhcp_client::lease &lease = status.lease_;
    const dhcp_client::statistics &counts = status.statistics_;
    NetworkDhcp report = {};

    report.state = static_cast<uint32_t>(status.state_);
    Put(lease.ip_address_, report.address);
    report.prefix_length = lease.prefix_length_;
    Put(lease.gateway_ip_address_, report.gateway);
    Put(lease.dns_server_ip_address_, report.dns_server);
    Put(lease.server_, report.server);
    report.lease_seconds = lease.lease_seconds_;
    report.acquired = TimeOf(lease.acquired_);
    report.renew = TimeOf(lease.renew_);
    report.rebind = TimeOf(lease.rebind_);
    report.expires = TimeOf(lease.expires_);
    report.discovers = counts.discovers_;
    report.requests = counts.requests_;
    report.offers = counts.offers_;
    report.acks = counts.acks_;
    report.naks = counts.naks_;
    report.ignored = counts.ignored_;
    report.leases = counts.leases_;
    report.renewals = counts.renewals_;
    report.losses = counts.losses_;
    report.releases = counts.releases_;
    report.declines = counts.declines_;
    report.defenses = counts.defenses_;

    return report;
}

NetworkIpv6Status ReportOf(const minimaltcpip::ipv6_status &status)
{
    NetworkIpv6Status report = {};

    report.reach = static_cast<uint32_t>(status.state_);
    report.managed = status.managed_ ? 1 : 0;
    report.other_configuration = status.other_configuration_ ? 1 : 0;
    report.dhcpv6_state = static_cast<uint32_t>(status.dhcpv6_state_);

    if (status.dns_server_)
    {
        Put(*status.dns_server_, report.dns_server);
    }

    Put(status.lease_.ip_address_, report.lease_address);
    report.lease_renew = TimeOf(status.lease_.renew_);
    report.lease_rebind = TimeOf(status.lease_.rebind_);
    report.lease_preferred_until = TimeOf(status.lease_.preferred_until_);
    report.lease_valid_until = TimeOf(status.lease_.valid_until_);

    for (const ipv6_addresses::entry &entry : status.addresses_)
    {
        NetworkIpv6Address &address = report.addresses[report.address_count++];

        Put(entry.prefix_.ip_address_, address.bytes);
        address.prefix_length = entry.prefix_.length_;
        address.state = AddressStateOf(entry);
        address.source = static_cast<uint32_t>(entry.source_);
        address.deprecated = (entry.state_ == ipv6_addresses::address_state::DEPRECATED) ? 1 : 0;
        address.preferred_until = TimeOf(entry.preferred_until_);
        address.valid_until = TimeOf(entry.valid_until_);
    }

    for (const router_list::router &entry : status.routers_)
    {
        NetworkIpv6Router &router = report.routers[report.router_count++];

        Put(entry.ip_address_, router.address);
        router.expires = TimeOf(entry.expires_);
    }

    return report;
}

NetworkNeighbour ReportOf(const arp_cache::entry &entry)
{
    NetworkNeighbour report = {.address = AddressOf(entry.ip_address_, 0),
                               .state = (entry.state_ == arp_cache::entry_state::RESOLVED) ? static_cast<uint32_t>(NETWORK_NEIGHBOUR_REACHABLE)
                                                                                           : static_cast<uint32_t>(NETWORK_NEIGHBOUR_RESOLVING),
                               .mac = {},
                               .reserved = {}};

    Put(entry.mac_address_, report.mac);

    return report;
}

NetworkNeighbour ReportOf(const neighbour_cache::entry &entry)
{
    NetworkNeighbour report = {.address = AddressOf(entry.ip_address_, 0), .state = static_cast<uint32_t>(entry.state_), .mac = {}, .reserved = {}};

    Put(entry.mac_address_, report.mac);

    return report;
}
