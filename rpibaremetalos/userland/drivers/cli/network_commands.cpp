// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <format>
#include <string.h>

#include <minimaltcpip.h>

#include "commands.h"
#include "events.h"
#include "heaps.h"
#include "inspect.h"
#include "management.h"
#include "net/address_conversion.h"
#include "net/network_calls.h"

//  The kernel configures interfaces and traces frames.  The rest is asked of the network service.

namespace
{
    using cli::CommandParser;
    using minimaltcpip::dhcp_message;
    using minimaltcpip::dns_name;
    using minimaltcpip::ip_address;
    using minimaltcpip::ipv4_address;
    using minimaltcpip::ipv6_address;
    using minimaltcpip::ipv6_settings;
    using minimaltcpip::ipv6_state;
    using minimaltcpip::mac_address;
    using minimaltcpip::network_stack;
    using minstd::byte_buffer;
    using minstd::chrono::milliseconds;

    constexpr uint32_t MAX_PING_COUNT = 1000;
    constexpr uint32_t DEFAULT_PING_COUNT = 4;
    constexpr size_t PING_PAYLOAD = 56;
    constexpr milliseconds PING_TIMEOUT(2000);
    constexpr uint64_t PING_INTERVAL_US = 1000000;
    constexpr milliseconds RELEASE_TIMEOUT = network_stack::MAX_RELEASE_WAIT + milliseconds(1000);
    constexpr uint64_t RELEASE_POLL_US = 20000;
    constexpr milliseconds RESOLVE_TIMEOUT(8000);
    constexpr uint32_t DEFAULT_MEASURE_SECONDS = 10;
    constexpr uint32_t MAX_MEASURE_SECONDS = 600;
    constexpr minimaltcpip::udp_port DISCARD_PORT(9);
    constexpr size_t BLAST_PAYLOAD = 1472;      //  a 1514-byte frame
    constexpr size_t BLAST_PAYLOAD_IPV6 = 1452; //  the same, behind IPv6's longer header
    constexpr milliseconds TCP_EXCHANGE_TIMEOUT(10000);
    constexpr size_t TCP_SHOWN = 64;            //  of what an exchange gets back

    bool Matches(const char *token, const char *word)
    {
        return (token != nullptr) && (strncmp(token, word, 16) == 0);
    }

    bool ParseCount(const char *text, uint32_t &count)
    {
        uint32_t value = 0;

        if ((text == nullptr) || (*text == '\0'))
        {
            return false;
        }

        for (; *text != '\0'; text++)
        {
            if ((*text < '0') || (*text > '9') || (value > MAX_PING_COUNT))
            {
                return false;
            }

            value = value * 10 + static_cast<uint32_t>(*text - '0');
        }

        count = value;

        return (value > 0) && (value <= MAX_PING_COUNT);
    }

    //  What sc_Manage gave for the network.

    NetworkResult ResultOf(int managed)
    {
        switch (managed)
        {
        case MANAGEMENT_SUCCESS:
            return NetworkResult::SUCCESS;
        case MANAGEMENT_NOT_RUNNING:
            return NetworkResult::NO_SERVICE;
        case MANAGEMENT_NOT_FOUND:
            return NetworkResult::NOT_CONFIGURED;
        case MANAGEMENT_NO_MEMORY:
            return NetworkResult::NO_MEMORY;
        default:
            return (managed > 0) ? static_cast<NetworkResult>(-managed) : NetworkResult::NOT_PERMITTED;
        }
    }

    NetworkResult Manage(uint32_t operation, minstd::string_view interface, const NetworkConfiguration &configuration = {})
    {
        ManagementNetwork request = {.interface_ = {}, .configuration_ = configuration};

        if (interface.length() >= sizeof(request.interface_))
        {
            return NetworkResult::NO_SUCH_INTERFACE;
        }

        memcpy(request.interface_, interface.data(), interface.length());

        return ResultOf(sc_Manage(operation, &request, sizeof(request)));
    }

    NetworkResult Configure(minstd::string_view interface, const NetworkConfiguration &configuration)
    {
        return Manage(MANAGEMENT_CONFIGURE_NETWORK, interface, configuration);
    }

    minstd::string_view Outcome(NetworkResult result, minstd::string_view success)
    {
        return (result == NetworkResult::SUCCESS) ? success : ToString(result);
    }

    //  Seconds from now, or "never" for no deadline.

    minstd::fixed_string<32> Until(int64_t deadline)
    {
        minstd::fixed_string<32> text("never");

        if (deadline != NETWORK_NEVER)
        {
            const int64_t now = NetworkNow();

            text.clear();
            minstd::format(text, "in {} s", (deadline > now) ? (deadline - now) / 1000 : 0);
        }

        return text;
    }

    minstd::fixed_string<16> OrNone(const ipv4_address &address)
    {
        return address.is_unspecified() ? minstd::fixed_string<16>("none") : minstd::fixed_string<16>(address.to_string().c_str());
    }

    minstd::string_view DhcpText(uint32_t state)
    {
        switch (state)
        {
        case NETWORK_DHCP_STOPPED:
            return "stopped";
        case NETWORK_DHCP_SELECTING:
            return "selecting";
        case NETWORK_DHCP_REQUESTING:
            return "requesting";
        case NETWORK_DHCP_REBOOTING:
            return "rebooting";
        case NETWORK_DHCP_CHECKING:
            return "checking";
        case NETWORK_DHCP_BOUND:
            return "bound";
        case NETWORK_DHCP_RENEWING:
            return "renewing";
        case NETWORK_DHCP_REBINDING:
            return "rebinding";
        default:
            return "unknown";
        }
    }

    minstd::string_view Dhcpv6Text(uint32_t state)
    {
        switch (state)
        {
        case NETWORK_DHCPV6_STOPPED:
            return "stopped";
        case NETWORK_DHCPV6_IDLE:
            return "idle";
        case NETWORK_DHCPV6_SOLICITING:
            return "soliciting";
        case NETWORK_DHCPV6_REQUESTING:
            return "requesting";
        case NETWORK_DHCPV6_BOUND:
            return "bound";
        case NETWORK_DHCPV6_RENEWING:
            return "renewing";
        case NETWORK_DHCPV6_REBINDING:
            return "rebinding";
        case NETWORK_DHCPV6_CONFIRMING:
            return "confirming";
        case NETWORK_DHCPV6_DECLINING:
            return "declining";
        case NETWORK_DHCPV6_INFORMING:
            return "informing";
        case NETWORK_DHCPV6_INFORMED:
            return "informed";
        default:
            return "unknown";
        }
    }

    void ShowDhcp(Session &session, const NetworkDhcp &dhcp)
    {
        line_buffer line;
        const minstd::string_view state = DhcpText(dhcp.state);

        if (Ipv4From(dhcp.address).is_unspecified())
        {
            if ((dhcp.state == NETWORK_DHCP_SELECTING) || (dhcp.state == NETWORK_DHCP_REQUESTING))
            {
                session << minstd::format(line, "  dhcp {}, {} discover(s) sent\n", state, dhcp.discovers);
            }
            else
            {
                session << minstd::format(line, "  dhcp {}\n", state);
            }
        }
        else if (dhcp.lease_seconds == dhcp_message::INFINITE_LEASE)
        {
            session << minstd::format(line, "  dhcp {}, server {}, lease infinite\n", state, Ipv4From(dhcp.server).to_string());
        }
        else
        {
            session << minstd::format(line, "  dhcp {}, server {}, lease {} s, renew {}, expires {}\n", state, Ipv4From(dhcp.server).to_string(),
                                      dhcp.lease_seconds, Until(dhcp.renew), Until(dhcp.expires));
        }
    }

    minstd::string_view SourceText(uint32_t source)
    {
        switch (source)
        {
        case NETWORK_SOURCE_LINK_LOCAL:
            return "link-local";
        case NETWORK_SOURCE_STATIC:
            return "static";
        case NETWORK_SOURCE_SLAAC:
            return "SLAAC";
        case NETWORK_SOURCE_DHCPV6:
            return "DHCPv6";
        default:
            return "unknown";
        }
    }

    minstd::string_view StateText(const NetworkIpv6Address &address)
    {
        switch (address.state)
        {
        case NETWORK_ADDRESS_CHECKING:
            return "being checked";
        case NETWORK_ADDRESS_IN_USE:
            return minstd::string_view((address.deprecated != 0) ? "deprecated" : "preferred");
        case NETWORK_ADDRESS_CONFLICT:
            return "another host has it";
        default:
            return "unknown";
        }
    }

    minstd::string_view NeighbourText(uint32_t state)
    {
        switch (state)
        {
        case NETWORK_NEIGHBOUR_RESOLVING:
            return "resolving";
        case NETWORK_NEIGHBOUR_REACHABLE:
            return "reachable";
        case NETWORK_NEIGHBOUR_STALE:
            return "stale";
        case NETWORK_NEIGHBOUR_DELAY:
            return "delay";
        case NETWORK_NEIGHBOUR_PROBE:
            return "probe";
        default:
            return "unknown";
        }
    }

    void ShowNeighbours(Session &session, const NetworkNeighbours &neighbours, uint32_t family)
    {
        line_buffer line;

        for (const NetworkNeighbour &neighbour : neighbours)
        {
            const minstd::optional<ip_address> address = AddressFrom(neighbour.address);

            if (!address || (neighbour.address.family != family))
            {
                continue;
            }

            const mac_address::string_type mac =
                (neighbour.state == NETWORK_NEIGHBOUR_RESOLVING) ? mac_address::string_type("(resolving)") : mac_address(neighbour.mac).to_string();

            if (family == NETWORK_IPV4)
            {
                session << minstd::format(line, "  neighbour {:<16} {}\n", address->to_string(), mac);
            }
            else
            {
                session << minstd::format(line, "  neighbour {} {}, {}\n", address->to_string(), mac, NeighbourText(neighbour.state));
            }
        }
    }

    void ShowIpv6(Session &session, const NetworkIpv6Status &status)
    {
        line_buffer line;
        const ipv6_address dns_server = Ipv6From(status.dns_server);
        const ipv6_address lease = Ipv6From(status.lease_address);
        const minstd::string_view dhcpv6 = Dhcpv6Text(status.dhcpv6_state);

        session << minstd::format(line, "  ipv6 {}, DNS {}\n", network_stack::to_string(static_cast<ipv6_state>(status.reach)),
                                  dns_server.is_unspecified() ? ipv6_address::string_type("none") : dns_server.to_string());

        for (uint32_t i = 0; i < status.address_count; i++)
        {
            const NetworkIpv6Address &address = status.addresses[i];

            session << minstd::format(line, "  inet6 {}/{}, {}, {}, valid {}\n", Ipv6From(address.bytes).to_string(), address.prefix_length,
                                      SourceText(address.source), StateText(address), Until(address.valid_until));
        }

        for (uint32_t i = 0; i < status.router_count; i++)
        {
            session << minstd::format(line, "  router {}, expires {}\n", Ipv6From(status.routers[i].address).to_string(), Until(status.routers[i].expires));
        }

        if ((status.managed != 0) || (status.other_configuration != 0))
        {
            session << minstd::format(line, "  a router asks for DHCPv6: {}\n", (status.managed != 0) ? "addresses and the rest" : "all but addresses");
        }

        if (!lease.is_unspecified())
        {
            session << minstd::format(line, "  dhcpv6 {}, lease {}, renew {}, expires {}\n", dhcpv6, lease.to_string(), Until(status.lease_renew),
                                      Until(status.lease_valid_until));
        }
        else if ((status.dhcpv6_state != NETWORK_DHCPV6_STOPPED) && (status.dhcpv6_state != NETWORK_DHCPV6_IDLE))
        {
            session << minstd::format(line, "  dhcpv6 {}\n", dhcpv6);
        }
    }

    void ShowIpv4(Session &session, minstd::string_view name, const NetworkInterface &interface)
    {
        line_buffer line;
        const NetworkValue<NetworkDhcp> dhcp = GetDhcpStatus(name);

        if (dhcp)
        {
            ShowDhcp(session, *dhcp);
        }

        if (interface.ipv4.state == NETWORK_ADDRESS_IN_USE)
        {
            session << minstd::format(line, "  inet {}/{}, gateway {}, DNS {}\n", Ipv4From(interface.ipv4.bytes).to_string(), interface.ipv4.prefix_length,
                                      OrNone(Ipv4From(interface.gateway)), OrNone(Ipv4From(interface.dns_server)));
        }
        else if (!dhcp && (interface.ipv4.state == NETWORK_ADDRESS_CHECKING))
        {
            session << "  address being checked with ARP\n";
        }
        else if (!dhcp && (interface.ipv4.state == NETWORK_ADDRESS_CONFLICT))
        {
            session << "  address conflict: another host has it\n";
        }
    }

    void ShowInterface(Session &session, const NetworkInterface &interface)
    {
        line_buffer line;
        const minstd::string_view name(interface.name);
        minstd::fixed_string<16> mtu("unknown");

        if (interface.mtu != 0)
        {
            minstd::format(mtu, "{}", interface.mtu);
        }

        session << minstd::format(line, "{}: link {}, MAC {}, MTU {}\n", name, (interface.link_up != 0) ? "up" : "down",
                                  mac_address(interface.mac).to_string(), mtu);
        session << minstd::format(line, "  {} frames ({} bytes) received, {} ({} bytes) sent\n", interface.frames_received, interface.bytes_received,
                                  interface.frames_sent, interface.bytes_sent);

        const NetworkValue<NetworkIpv6Status> ipv6 = GetIpv6Status(name);
        const bool has_ipv4 = interface.ipv4_mode != NETWORK_OFF;
        const bool has_ipv6 = ipv6 && (ipv6->reach != NETWORK_REACH_OFF);

        if (!has_ipv4 && !has_ipv6)
        {
            session << "  not configured\n";
            return;
        }

        const NetworkValue<NetworkNeighbours> neighbours = GetNeighbours(name);

        if (has_ipv4)
        {
            ShowIpv4(session, name, interface);
            ShowNeighbours(session, neighbours.value_or(NetworkNeighbours()), NETWORK_IPV4);
        }

        if (has_ipv6)
        {
            ShowIpv6(session, *ipv6);
            ShowNeighbours(session, neighbours.value_or(NetworkNeighbours()), NETWORK_IPV6);
        }
    }

    void ShowInterfaces(Session &session)
    {
        NetworkResult ended = NetworkResult::SUCCESS;

        for (uint32_t number = 1; ended == NetworkResult::SUCCESS; number++)
        {
            const NetworkValue<NetworkInterface> interface = GetNetworkInterface(number);

            if (interface)
            {
                ShowInterface(session, *interface);
            }

            ended = interface.result_code();
        }

        if (ended != NetworkResult::NO_SUCH_INTERFACE)
        {
            line_buffer line;

            session << minstd::format(line, "net: {}\n", ToString(ended));
        }
    }

    void ShowCounters(Session &session)
    {
        line_buffer line;
        const NetworkValue<NetworkCounters> counters = GetNetworkCounters();

        if (!counters)
        {
            return;
        }

        session << "counters:\n";

        for (const NetworkCounter &counter : *counters)
        {
            session << minstd::format(line, "  {:<24} {}\n", counter.name, counter.value);
        }
    }

    void Up(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const char *name = parser.NextToken();
        const char *prefix = parser.NextToken();
        const char *gateway = parser.NextToken();
        const char *dns = parser.NextToken();
        const ipv4_address::prefix_parse_result address = ipv4_address::from_prefix_string(minstd::string_view(prefix));
        const ipv4_address::parse_result gateway_address = ipv4_address::from_string(minstd::string_view(gateway));
        const ipv4_address::parse_result dns_address = ipv4_address::from_string(minstd::string_view(dns));

        if ((name == nullptr) || !address || ((gateway != nullptr) && !gateway_address) || ((dns != nullptr) && !dns_address))
        {
            session << "Usage: net up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]]\n";
            return;
        }

        network_stack::configuration configuration;

        configuration.ip_address_ = address->ip_address_;
        configuration.prefix_length_ = address->length_;

        if (gateway != nullptr)
        {
            configuration.gateway_ip_address_ = *gateway_address;
        }

        if (dns != nullptr)
        {
            configuration.dns_server_ip_address_ = *dns_address;
        }

        const NetworkResult result = Configure(minstd::string_view(name), ConfigurationOf(configuration));

        session << minstd::format(line, "{}: {}\n", name, Outcome(result, "configured, checking the address with ARP"));
    }

    void Dhcp(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            session << "Usage: net dhcp INTERFACE\n";
            return;
        }

        const NetworkResult result = Configure(minstd::string_view(name), {.family = NETWORK_IPV4, .mode = NETWORK_AUTOMATIC});

        session << minstd::format(line, "{}: {}\n", name, Outcome(result, "DHCP started"));
    }

    //  net ipv6 INTERFACE [ADDRESS/PREFIX [GATEWAY]] [dns ADDRESS], or net ipv6 INTERFACE off.

    void Ipv6(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const char *name = parser.NextToken();
        const char *token = parser.NextToken();
        const auto usage = [&]()
        { session << "Usage: net ipv6 INTERFACE [ADDRESS/PREFIX [GATEWAY]] [dns ADDRESS] | net ipv6 INTERFACE off\n"; };

        if (name == nullptr)
        {
            usage();
            return;
        }

        if (Matches(token, "off") && (parser.NextToken() == nullptr))
        {
            const NetworkResult result = Configure(minstd::string_view(name), {.family = NETWORK_IPV6, .mode = NETWORK_OFF});

            session << minstd::format(line, "{}: {}\n", name, Outcome(result, "IPv6 off"));
            return;
        }

        ipv6_settings settings;

        if ((token != nullptr) && !Matches(token, "dns"))
        {
            const ipv6_address::prefix_parse_result address = ipv6_address::from_prefix_string(minstd::string_view(token));

            if (!address)
            {
                usage();
                return;
            }

            settings.address_ = *address;
            token = parser.NextToken();

            if ((token != nullptr) && !Matches(token, "dns"))
            {
                const ipv6_address::parse_result gateway = ipv6_address::from_string(minstd::string_view(token));

                if (!gateway)
                {
                    usage();
                    return;
                }

                settings.gateway_ = *gateway;
                token = parser.NextToken();
            }
        }

        if (Matches(token, "dns"))
        {
            const ipv6_address::parse_result dns = ipv6_address::from_string(minstd::string_view(parser.NextToken()));

            if (!dns)
            {
                usage();
                return;
            }

            settings.dns_server_ = *dns;
            token = parser.NextToken();
        }

        if (token != nullptr)
        {
            usage();
            return;
        }

        const NetworkResult result = Configure(minstd::string_view(name), ConfigurationOf(settings));

        session << minstd::format(line, "{}: {}\n", name, Outcome(result, "IPv6 started, checking its addresses"));
    }

    //  Both families.  A DHCP lease goes back in the background, so this waits for it.

    NetworkResult Deconfigure(minstd::string_view name)
    {
        const NetworkResult ipv4 = Configure(name, {.family = NETWORK_IPV4, .mode = NETWORK_OFF});
        const NetworkResult ipv6 = Configure(name, {.family = NETWORK_IPV6, .mode = NETWORK_OFF});
        const int64_t deadline = NetworkNow() + RELEASE_TIMEOUT.count();

        while ((ipv4 == NetworkResult::SUCCESS) && (NetworkNow() < deadline))
        {
            const NetworkValue<NetworkInterface> now = GetNetworkInterface(name);

            if (!now || (now->ipv4_mode == NETWORK_OFF))
            {
                break;
            }

            AwaitEvent(RELEASE_POLL_US);
        }

        if (ipv4 == NetworkResult::NOT_CONFIGURED)
        {
            return ipv6;
        }

        return ((ipv4 == NetworkResult::SUCCESS) && (ipv6 != NetworkResult::NOT_CONFIGURED)) ? ipv6 : ipv4;
    }

    void Down(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            session << "Usage: net down INTERFACE\n";
            return;
        }

        const NetworkResult result = Deconfigure(minstd::string_view(name));

        session << minstd::format(line, "{}: {}\n", name, Outcome(result, "deconfigured"));
    }

    void ShowTrace(Session &session, minstd::string_view name)
    {
        line_buffer line;
        uint32_t frames = 0;

        if (const NetworkValue<uint32_t> number = NetworkInterfaceNumber(name); !number)
        {
            session << minstd::format(line, "{}: {}\n", name, ToString(number.result_code()));
            return;
        }

        const bool all = InspectEach<TracedFrameInformation>(INSPECT_TRACED_FRAMES, [&](const TracedFrameInformation &frame)
        {
            if (TextOf(frame.interface_) == name)
            {
                session << minstd::format(line, "{:>3} {}\n", ++frames, TextOf(frame.text_));
            }
        });

        session << (all ? minstd::format(line, "{}: {} frame(s) traced\n", name, frames)
                        : minstd::format(line, "{}: {}\n", name, ToString(NetworkResult::NO_SERVICE)));
    }

    void Trace(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const char *name = parser.NextToken();
        const char *action = parser.NextToken();

        if ((name == nullptr) || ((action != nullptr) && !Matches(action, "show")))
        {
            session << "Usage: net trace INTERFACE [show]\n";
            return;
        }

        if (action != nullptr)
        {
            ShowTrace(session, minstd::string_view(name));
            return;
        }

        const NetworkResult result = Manage(MANAGEMENT_TRACE_NETWORK, minstd::string_view(name));

        if (result == NetworkResult::SUCCESS)
        {
            session << minstd::format(line, "{}: tracing ARP, unicast IPv4 and IPv6 frames both ways; `net trace {} show` to see them\n", name, name);
        }
        else
        {
            session << minstd::format(line, "{}: {}\n", name, ToString(result));
        }
    }

    //  An address of either family, and after a '%' the interface a link-local one is on: "fe80::1%tnic0".

    struct Host
    {
        ip_address address_;
        minstd::string_view zone_;
    };

    minstd::optional<Host> ParseHost(minstd::string_view text)
    {
        const size_t percent = text.find('%');
        const ip_address::parse_result address = ip_address::from_string(text.substr(0, percent));

        if (!address)
        {
            return minstd::nullopt;
        }

        if (percent == minstd::string_view::npos)
        {
            return Host{.address_ = *address, .zone_ = {}};
        }

        const minstd::string_view zone = text.substr(percent + 1);

        if (!NetworkInterfaceNumber(zone))
        {
            return minstd::nullopt;
        }

        return Host{.address_ = *address, .zone_ = zone};
    }

    bool ParseSeconds(const char *text, uint32_t &seconds)
    {
        seconds = DEFAULT_MEASURE_SECONDS;

        return (text == nullptr) || (ParseCount(text, seconds) && (seconds <= MAX_MEASURE_SECONDS));
    }

    //  Bits per second over 'elapsed_us', in hundredths of a Mbit/s.

    uint64_t CentiMbps(uint64_t bytes, uint64_t elapsed_us)
    {
        return (elapsed_us == 0) ? 0 : (bytes * 8 * 100) / elapsed_us;
    }

    void Blast(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const minstd::optional<Host> host = ParseHost(minstd::string_view(parser.NextToken()));
        uint32_t seconds;

        if (!host || !ParseSeconds(parser.NextToken(), seconds))
        {
            session << "Usage: net blast ADDRESS[%INTERFACE] [SECONDS]\n";
            return;
        }

        const ip_address destination = host->address_;
        const size_t length = destination.is_ipv6() ? BLAST_PAYLOAD_IPV6 : BLAST_PAYLOAD;

        session << minstd::format(line, "{}: {} s of {}-byte UDP datagrams to port {}\n", destination.to_string(), seconds, length,
                                  DISCARD_PORT.value());

        const UdpBlastResult result = UdpBlast(destination, DISCARD_PORT, length, milliseconds(seconds * 1000ULL), host->zone_);

        if (result.result_ != NetworkResult::SUCCESS)
        {
            session << minstd::format(line, "{}: {}\n", destination.to_string(), ToString(result.result_));
            return;
        }

        const uint64_t rate = CentiMbps(result.datagrams_ * length, result.elapsed_us_);

        session << minstd::format(line, "{} datagrams in {} ms: {}.{:02} Mbit/s of UDP payload; the ring was full {} time(s)\n",
                                  result.datagrams_, result.elapsed_us_ / 1000, rate / 100, rate % 100, result.full_waits_);
    }

    minstd::optional<minimaltcpip::tcp_port> ParsePort(minstd::string_view text)
    {
        uint32_t value = 0;

        for (size_t i = 0; i < text.size(); i++)
        {
            if ((text[i] < '0') || (text[i] > '9') || (value > 0xFFFF))
            {
                return minstd::nullopt;
            }

            value = value * 10 + static_cast<uint32_t>(text[i] - '0');
        }

        if ((value == 0) || (value > 0xFFFF))
        {
            return minstd::nullopt;
        }

        return minimaltcpip::tcp_port(static_cast<uint16_t>(value));
    }

    //  Sends TEXT, finishes, and shows what came back before the peer finished too.  A name's addresses are tried in
    //      turn.

    void Tcp(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const minstd::string_view target(parser.NextToken());
        const minstd::optional<Host> host = ParseHost(target);
        const minstd::optional<minimaltcpip::tcp_port> port = ParsePort(minstd::string_view(parser.NextToken()));
        const minstd::string_view text(parser.NextToken());

        if ((!host && !dns_name::parse(target)) || !port || text.empty())
        {
            session << "Usage: net tcp ADDRESS[%INTERFACE]|NAME PORT TEXT\n";
            return;
        }

        byte_buffer<MAX_CLI_COMMAND_LENGTH> request;

        for (size_t i = 0; i < text.size(); i++)
        {
            request.append(static_cast<uint8_t>(text[i]));
        }

        const TcpReplyResult reply = host ? TcpExchange({.ip_address_ = host->address_, .port_ = *port}, request.view(), TCP_EXCHANGE_TIMEOUT,
                                                        __os_dynamic_heap_resource, host->zone_)
                                          : TcpExchange(target, *port, request.view(), TCP_EXCHANGE_TIMEOUT, __os_dynamic_heap_resource);

        if (!reply)
        {
            session << minstd::format(line, "{} port {}: {}\n", target, port->value(), ToString(reply.result_code()));
            return;
        }

        const minstd::byte_view received = (*reply)->view();
        minstd::fixed_string<TCP_SHOWN + 1> shown;

        for (size_t i = 0; (i < received.length()) && (i < TCP_SHOWN); i++)
        {
            const uint8_t byte = received[i];

            shown.push_back(((byte >= ' ') && (byte < 0x7F)) ? static_cast<char>(byte) : '.');
        }

        session << minstd::format(line, "{} port {}: {} bytes sent, {} back: {}\n", target, port->value(), request.length(),
                                  received.length(), shown);
    }

    void TcpBlastCommand(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const minstd::optional<Host> host = ParseHost(minstd::string_view(parser.NextToken()));
        const minstd::optional<minimaltcpip::tcp_port> port = ParsePort(minstd::string_view(parser.NextToken()));
        uint32_t seconds;

        if (!host || !port || !ParseSeconds(parser.NextToken(), seconds))
        {
            session << "Usage: net tcpblast ADDRESS[%INTERFACE] PORT [SECONDS]\n";
            return;
        }

        const ip_address::string_type address = host->address_.to_string();

        session << minstd::format(line, "{} port {}: {} s of TCP\n", address, port->value(), seconds);

        const TcpTransferResult result = TcpBlast({.ip_address_ = host->address_, .port_ = *port}, milliseconds(seconds * 1000ULL), host->zone_);

        if (result.connections_ == 0)
        {
            session << minstd::format(line, "{} port {}: {}\n", address, port->value(), ToString(result.result_));
            return;
        }

        if (result.result_ != NetworkResult::SUCCESS)
        {
            session << minstd::format(line, "{} port {}: {}, after {} bytes\n", address, port->value(), ToString(result.result_), result.bytes_);
            return;
        }

        const uint64_t rate = CentiMbps(result.bytes_, result.elapsed_us_);

        session << minstd::format(line, "{} bytes in {} ms, all acknowledged: {}.{:02} Mbit/s\n", result.bytes_, result.elapsed_us_ / 1000,
                                  rate / 100, rate % 100);
    }

    void TcpSinkCommand(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const minstd::optional<minimaltcpip::tcp_port> port = ParsePort(minstd::string_view(parser.NextToken()));
        uint32_t seconds;

        if (!port || !ParseSeconds(parser.NextToken(), seconds))
        {
            session << "Usage: net tcpsink PORT [SECONDS]\n";
            return;
        }

        session << minstd::format(line, "port {}: listening for {} s\n", port->value(), seconds);

        const TcpTransferResult result = TcpSink(*port, milliseconds(seconds * 1000ULL));

        if (result.result_ != NetworkResult::SUCCESS)
        {
            session << minstd::format(line, "port {}: {}\n", port->value(), ToString(result.result_));
            return;
        }

        const uint64_t rate = CentiMbps(result.bytes_, result.elapsed_us_);

        session << minstd::format(line, "{} connection(s), {} bytes in {} ms: {}.{:02} Mbit/s\n", result.connections_, result.bytes_,
                                  result.elapsed_us_ / 1000, rate / 100, rate % 100);
    }

    void Rate(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const char *name = parser.NextToken();
        uint32_t seconds;

        if ((name == nullptr) || !ParseSeconds(parser.NextToken(), seconds))
        {
            session << "Usage: net rate INTERFACE [SECONDS]\n";
            return;
        }

        const NetworkValue<NetworkInterface> before = GetNetworkInterface(minstd::string_view(name));
        const int64_t start_ms = NetworkNow();

        if (!before)
        {
            session << minstd::format(line, "{}: {}\n", name, ToString(before.result_code()));
            return;
        }

        session << minstd::format(line, "{}: counting for {} s\n", name, seconds);

        Pause(seconds * 1000000ULL);

        const NetworkValue<NetworkInterface> after = GetNetworkInterface(minstd::string_view(name));

        //  A service that was restarted counts from 0.

        if (!after || (after->frames_received < before->frames_received) || (after->frames_sent < before->frames_sent))
        {
            session << minstd::format(line, "{}: {}\n", name, ToString(after ? NetworkResult::STALE_HANDLE : after.result_code()));
            return;
        }

        const uint64_t elapsed_us = static_cast<uint64_t>(NetworkNow() - start_ms) * 1000;
        const uint64_t in = CentiMbps(after->bytes_received - before->bytes_received, elapsed_us);
        const uint64_t out = CentiMbps(after->bytes_sent - before->bytes_sent, elapsed_us);

        session << minstd::format(line, "{}: received {} frames, {}.{:02} Mbit/s; sent {} frames, {}.{:02} Mbit/s\n", name,
                                  after->frames_received - before->frames_received, in / 100, in % 100,
                                  after->frames_sent - before->frames_sent, out / 100, out % 100);
    }
} // namespace

void Net(CommandParser &parser, Session &session)
{
    const char *token = parser.NextToken();

    if (token == nullptr)
    {
        ShowInterfaces(session);
        ShowCounters(session);
    }
    else if (Matches(token, "up"))
    {
        Up(parser, session);
    }
    else if (Matches(token, "dhcp"))
    {
        Dhcp(parser, session);
    }
    else if (Matches(token, "down"))
    {
        Down(parser, session);
    }
    else if (Matches(token, "ipv6"))
    {
        Ipv6(parser, session);
    }
    else if (Matches(token, "trace"))
    {
        Trace(parser, session);
    }
    else if (Matches(token, "blast"))
    {
        Blast(parser, session);
    }
    else if (Matches(token, "rate"))
    {
        Rate(parser, session);
    }
    else if (Matches(token, "tcp"))
    {
        Tcp(parser, session);
    }
    else if (Matches(token, "tcpblast"))
    {
        TcpBlastCommand(parser, session);
    }
    else if (Matches(token, "tcpsink"))
    {
        TcpSinkCommand(parser, session);
    }
    else
    {
        session << "Usage: net [up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]] | dhcp INTERFACE | down INTERFACE |\n"
                   "            ipv6 INTERFACE [ADDRESS/PREFIX [GATEWAY]] [dns ADDRESS] | ipv6 INTERFACE off | trace INTERFACE [show] |\n"
                   "            blast HOST [SECONDS] | rate INTERFACE [SECONDS] | tcp HOST|NAME PORT TEXT |\n"
                   "            tcpblast HOST PORT [SECONDS] | tcpsink PORT [SECONDS]]\n"
                   "  HOST is ADDRESS[%INTERFACE]: a link-local IPv6 address names its interface when several have IPv6\n";
    }
}

void PingHost(CommandParser &parser, Session &session)
{
    line_buffer line;
    uint32_t count = DEFAULT_PING_COUNT;

    const char *target = parser.NextToken();
    const char *count_text = parser.NextToken();
    minstd::optional<Host> host = ParseHost(minstd::string_view(target));

    if ((target == nullptr) || ((count_text != nullptr) && !ParseCount(count_text, count)) ||
        (!host && !dns_name::parse(minstd::string_view(target))))
    {
        session << "Usage: ping ADDRESS[%INTERFACE]|NAME [COUNT]\n";
        return;
    }

    if (!host)
    {
        const LookupOutcome resolved = Resolve(minstd::string_view(target), RESOLVE_TIMEOUT);

        if (resolved.result_ != NetworkResult::SUCCESS)
        {
            session << minstd::format(line, "ping: {}: {}\n", target, ToString(resolved.result_));
            return;
        }

        host = Host{.address_ = resolved.addresses_.front(), .zone_ = {}};
        session << minstd::format(line, "{} is {}\n", target, host->address_.to_string());
    }

    const ip_address destination = host->address_;

    uint32_t received = 0;

    for (uint32_t sequence = 1; sequence <= count; sequence++)
    {
        const PingOutcome result = Ping(destination, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT, host->zone_);

        if (result.result_ == NetworkResult::SUCCESS)
        {
            received++;
            session << minstd::format(line, "{} bytes from {}: seq={} time={}.{:03} ms\n", PING_PAYLOAD + 8,
                                      result.responder_.to_string(), sequence, result.round_trip_us_ / 1000,
                                      result.round_trip_us_ % 1000);
        }
        else if (result.result_ == NetworkResult::UNREACHABLE)
        {
            session << minstd::format(line, "from {}: seq={} ICMP type {} code {}\n", result.responder_.to_string(), sequence,
                                      result.error_type_, result.error_code_);
        }
        else
        {
            session << minstd::format(line, "seq={}: {}\n", sequence, ToString(result.result_));
        }

        if (sequence < count)
        {
            Pause(PING_INTERVAL_US);
        }
    }

    session << minstd::format(line, "{}: {} sent, {} received\n", destination.to_string(), count, received);
}

void Nslookup(CommandParser &parser, Session &session)
{
    line_buffer line;
    const char *name = parser.NextToken();

    if (name == nullptr)
    {
        session << "Usage: nslookup NAME\n";
        return;
    }

    if (!dns_name::parse(minstd::string_view(name)))
    {
        session << minstd::format(line, "{}: bad name\n", name);
        return;
    }

    const LookupOutcome result = Resolve(minstd::string_view(name), RESOLVE_TIMEOUT);

    if (result.result_ == NetworkResult::SUCCESS)
    {
        session << minstd::format(line, "{}: {}", name, result.addresses_.front().to_string());

        for (size_t i = 1; i < result.addresses_.size(); i++)
        {
            session << minstd::format(line, ", {}", result.addresses_[i].to_string());
        }

        session << minstd::string_view((result.queries_ == 0) ? " (cached)\n" : "\n");
    }
    else
    {
        session << minstd::format(line, "{}: {}\n", name, ToString(result.result_));
    }
}
