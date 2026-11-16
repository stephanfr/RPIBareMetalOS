// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/net_command.h"

#include <format>
#include <string.h>

#include "devices/physical_timer.h"
#include "net/icmp.h"
#include "net/ipv4.h"
#include "net/net_bytes.h"
#include "net/network.h"
#include "net/udp.h"
#include "task/tasks.h"

namespace cli::commands
{
    const CLINetCommand CLINetCommand::instance;
    const CLIPingCommand CLIPingCommand::instance;
    const CLINslookupCommand CLINslookupCommand::instance;

    namespace
    {
        using minstd::chrono::microseconds;
        using minstd::chrono::milliseconds;

        constexpr uint32_t MAX_PING_COUNT = 1000;
        constexpr uint32_t DEFAULT_PING_COUNT = 4;
        constexpr size_t PING_PAYLOAD = 56;
        constexpr milliseconds PING_TIMEOUT(2000);
        constexpr microseconds PING_INTERVAL(1000000);
        constexpr milliseconds RESOLVE_TIMEOUT(8000);
        constexpr uint32_t DEFAULT_MEASURE_SECONDS = 10;
        constexpr uint32_t MAX_MEASURE_SECONDS = 600;
        constexpr uint16_t DISCARD_PORT = 9;
        constexpr size_t BLAST_PAYLOAD = 1472;      //  a 1514-byte frame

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

        uint64_t NowMs()
        {
            return static_cast<uint64_t>(minstd::chrono::duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count());
        }

        //  Seconds from now until 'deadline_ms', for a lease's times.

        uint64_t SecondsUntil(uint64_t deadline_ms)
        {
            const uint64_t now = NowMs();

            return (deadline_ms > now) ? (deadline_ms - now) / 1000 : 0;
        }

        void ShowDhcp(CLISessionContext &context, const char *name)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            IPv4Address::ToStringBuffer server;
            NetworkStack::DhcpStatus status;

            if (!GetDhcpStatus(name, status) || (status.state == DhcpClient::State::STOPPED))
            {
                return;
            }

            if (status.lease.address.IsUnspecified())
            {
                context << minstd::format(buffer, "  dhcp {}, {} discover(s) sent\n", ToString(status.state), status.statistics.discovers);
                return;
            }

            if (status.lease.lease_seconds == DHCP_INFINITE_LEASE)
            {
                context << minstd::format(buffer, "  dhcp {}, server {}, lease infinite\n", ToString(status.state),
                                          status.lease.server.ToString(server));
                return;
            }

            context << minstd::format(buffer, "  dhcp {}, server {}, lease {} s, renew in {} s, expires in {} s\n", ToString(status.state),
                                      status.lease.server.ToString(server), status.lease.lease_seconds, SecondsUntil(status.lease.renew_ms),
                                      SecondsUntil(status.lease.expires_ms));
        }

        void ShowInterfaces(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            MACAddress::ToStringBuffer mac;
            IPv4Address::ToStringBuffer address;
            IPv4Address::ToStringBuffer gateway;

            for (uint32_t i = 0; i < NetworkInterfaceCount(); i++)
            {
                NetworkInterface &nic = *GetNetworkInterface(i);
                NetworkStack::Configuration configuration;

                const InterfaceCounters counters = nic.Counters();

                context << minstd::format(buffer, "{}: link {}, MAC {}, MTU {}\n", nic.Name(), nic.LinkUp() ? "up" : "down",
                                          nic.Address().ToString(mac), nic.MTU());
                context << minstd::format(buffer, "  {} frames ({} bytes) received, {} ({} bytes) sent\n", counters.frames_received,
                                          counters.bytes_received, counters.frames_sent, counters.bytes_sent);

                if (!GetNetworkInterfaceConfiguration(nic.Name(), configuration))
                {
                    context << "  not configured\n";
                    continue;
                }

                ShowDhcp(context, nic.Name());

                if (configuration.address.IsUnspecified())
                {
                    continue;
                }

                IPv4Address::ToStringBuffer dns;

                context << minstd::format(buffer, "  inet {}/{}, gateway {}, DNS {}\n", configuration.address.ToString(address),
                                          configuration.prefix_length,
                                          configuration.gateway.IsUnspecified() ? "none" : configuration.gateway.ToString(gateway),
                                          configuration.dns_server.IsUnspecified() ? "none" : configuration.dns_server.ToString(dns));

                ArpCache::Entry neighbours[ArpCache::ENTRIES];
                const uint32_t count = GetNeighbours(nic.Name(), neighbours, ArpCache::ENTRIES);

                for (uint32_t n = 0; n < count; n++)
                {
                    const bool resolved = (neighbours[n].state == ArpCache::State::RESOLVED);

                    context << minstd::format(buffer, "  neighbour {:<16} {}\n", neighbours[n].address.ToString(address),
                                              resolved ? neighbours[n].hardware.ToString(mac) : "(resolving)");
                }
            }
        }

        void ShowCounters(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            context << "counters:\n";

            for (uint32_t i = 0; i < static_cast<uint32_t>(NetworkStack::Counter::COUNT); i++)
            {
                const NetworkStack::Counter counter = static_cast<NetworkStack::Counter>(i);

                context << minstd::format(buffer, "  {:<24} {}\n", ToString(counter), GetNetworkCounter(counter));
            }
        }

        void Up(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();
            const char *prefix = parser.NextToken();
            const char *gateway = parser.NextToken();
            const char *dns = parser.NextToken();
            NetworkStack::Configuration configuration;

            if ((name == nullptr) || !IPv4Address::FromPrefixString(prefix, configuration.address, configuration.prefix_length) ||
                ((gateway != nullptr) && !IPv4Address::FromString(gateway, configuration.gateway)) ||
                ((dns != nullptr) && !IPv4Address::FromString(dns, configuration.dns_server)))
            {
                context << "Usage: net up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]]\n";
                return;
            }

            const NetworkResult result = ConfigureNetworkInterface(name, configuration);

            context << minstd::format(buffer, "{}: {}\n", name, (result == NetworkResult::SUCCESS) ? "configured" : ToString(result));
        }

        void Dhcp(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();

            if (name == nullptr)
            {
                context << "Usage: net dhcp INTERFACE\n";
                return;
            }

            const NetworkResult result = StartDhcp(name);

            context << minstd::format(buffer, "{}: {}\n", name, (result == NetworkResult::SUCCESS) ? "DHCP started" : ToString(result));
        }

        void Down(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();

            if (name == nullptr)
            {
                context << "Usage: net down INTERFACE\n";
                return;
            }

            const NetworkResult result = DeconfigureNetworkInterface(name);

            context << minstd::format(buffer, "{}: {}\n", name, (result == NetworkResult::SUCCESS) ? "deconfigured" : ToString(result));
        }

        //  An IPv4 packet as the stack would judge it, so a dropped one shows why.  'captured' bytes of a packet of
        //      'length' are at 'data'.

        void DescribeIPv4(CLISessionContext &context, const uint8_t *data, size_t captured, size_t length)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            IPv4Address::ToStringBuffer source;
            IPv4Address::ToStringBuffer destination;
            IPv4Header header;
            const IPv4ParseResult result = ParseIPv4Header(data, length, header);

            if (result != IPv4ParseResult::SUCCESS)
            {
                context << minstd::format(buffer, "IPv4, malformed: {}; header", ToString(result));

                for (size_t i = 0; (i < IPV4_HEADER_SIZE) && (i < captured); i++)
                {
                    context << minstd::format(buffer, " {:02x}", static_cast<uint32_t>(data[i]));
                }

                return;
            }

            context << minstd::format(buffer, "IPv4 {} > {}, ttl {}, length {}", header.source.ToString(source),
                                      header.destination.ToString(destination), static_cast<uint32_t>(header.ttl), header.total_length);

            const uint8_t *payload = data + header.header_length;
            const size_t held = (captured > header.header_length) ? captured - header.header_length : 0;

            if (header.IsFragment())
            {
                context << ", a fragment";
            }
            else if ((header.protocol == IP_PROTOCOL_ICMP) && (held >= ICMP_HEADER_SIZE))
            {
                const bool echo = (payload[0] == ICMP_ECHO_REQUEST) || (payload[0] == ICMP_ECHO_REPLY);

                context << minstd::format(buffer, ", ICMP type {} code {}", static_cast<uint32_t>(payload[0]), static_cast<uint32_t>(payload[1]));

                if (echo)
                {
                    context << minstd::format(buffer, " id {:#x} seq {}", static_cast<uint32_t>(LoadBE16(payload + 4)), static_cast<uint32_t>(LoadBE16(payload + 6)));
                }
            }
            else if ((header.protocol == IP_PROTOCOL_UDP) && (held >= UDP_HEADER_SIZE))
            {
                context << minstd::format(buffer, ", UDP {} > {}", static_cast<uint32_t>(LoadBE16(payload)), static_cast<uint32_t>(LoadBE16(payload + 2)));
            }
            else
            {
                context << minstd::format(buffer, ", protocol {}", static_cast<uint32_t>(header.protocol));
            }
        }

        void ShowTrace(CLISessionContext &context, const NetworkInterface &nic)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            FrameTrace frame;
            uint32_t index = 0;

            for (; nic.TracedFrame(index, frame); index++)
            {
                MACAddress::ToStringBuffer source;
                MACAddress::ToStringBuffer destination;
                IPv4Address::ToStringBuffer address;
                const size_t captured = (frame.length < FrameTrace::BYTES) ? frame.length : FrameTrace::BYTES;
                EthernetHeader header;
                ArpPacket arp;

                ParseEthernetHeader(frame.bytes, captured, header);

                context << minstd::format(buffer, "{:>3} {} {} > {}, {} bytes: ", index + 1, frame.outbound ? "out" : "in ",
                                          header.source.ToString(source), header.destination.ToString(destination), static_cast<uint32_t>(frame.length));

                if (header.ethertype == ETHERTYPE_IPV4)
                {
                    DescribeIPv4(context, frame.bytes + ETHERNET_HEADER_SIZE, captured - ETHERNET_HEADER_SIZE,
                                 frame.length - ETHERNET_HEADER_SIZE);
                }
                else if ((header.ethertype == ETHERTYPE_ARP) &&
                         ParseArpPacket(frame.bytes + ETHERNET_HEADER_SIZE, captured - ETHERNET_HEADER_SIZE, arp))
                {
                    context << minstd::format(buffer, "ARP {} {}", (arp.operation == ARP_REQUEST) ? "who has" : "reply,",
                                              (arp.operation == ARP_REQUEST) ? arp.target_address.ToString(address)
                                                                             : arp.sender_address.ToString(address));

                    if (arp.operation != ARP_REQUEST)
                    {
                        context << minstd::format(buffer, " is at {}", arp.sender_hardware.ToString(source));
                    }
                }
                else
                {
                    context << minstd::format(buffer, "ethertype {:#06x}", static_cast<uint32_t>(header.ethertype));
                }

                context << "\n";
            }

            context << minstd::format(buffer, "{}: {} frame(s) traced\n", nic.Name(), index);
        }

        void Trace(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();
            const char *action = parser.NextToken();
            NetworkInterface *nic = (name != nullptr) ? FindNetworkInterface(name) : nullptr;

            if ((name == nullptr) || ((action != nullptr) && !Matches(action, "show")))
            {
                context << "Usage: net trace INTERFACE [show]\n";
            }
            else if (nic == nullptr)
            {
                context << minstd::format(buffer, "{}: no such interface\n", name);
            }
            else if (action != nullptr)
            {
                ShowTrace(context, *nic);
            }
            else if (nic->StartTrace())
            {
                context << minstd::format(buffer, "{}: tracing ARP and unicast IPv4 frames both ways; `net trace {} show` to see them\n", name, name);
            }
            else
            {
                context << minstd::format(buffer, "{}: can't be traced\n", name);
            }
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

        void Blast(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            IPv4Address::ToStringBuffer text;
            const char *target = parser.NextToken();
            IPv4Address destination;
            uint32_t seconds;

            if (!IPv4Address::FromString(target, destination) || !ParseSeconds(parser.NextToken(), seconds))
            {
                context << "Usage: net blast ADDRESS [SECONDS]\n";
                return;
            }

            context << minstd::format(buffer, "{}: {} s of {}-byte UDP datagrams to port {}\n", destination.ToString(text), seconds,
                                      BLAST_PAYLOAD, DISCARD_PORT);

            const UdpBlastResult result = UdpBlast(destination, DISCARD_PORT, BLAST_PAYLOAD, milliseconds(seconds * 1000ULL));

            if (result.state != UdpExchangeResult::REPLIED)
            {
                context << minstd::format(buffer, "{}: {}\n", destination.ToString(text),
                                          (result.state == UdpExchangeResult::NO_ROUTE) ? "no route, or no ARP reply" : ToString(result.state));
                return;
            }

            const uint64_t rate = CentiMbps(result.datagrams * BLAST_PAYLOAD, result.elapsed_us);

            context << minstd::format(buffer, "{} datagrams in {} ms: {}.{:02} Mbit/s of UDP payload; the ring was full {} time(s)\n",
                                      result.datagrams, result.elapsed_us / 1000, rate / 100, rate % 100, result.full_waits);
        }

        void Rate(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();
            NetworkInterface *nic = (name != nullptr) ? FindNetworkInterface(name) : nullptr;
            uint32_t seconds;

            if ((name == nullptr) || !ParseSeconds(parser.NextToken(), seconds))
            {
                context << "Usage: net rate INTERFACE [SECONDS]\n";
                return;
            }

            if (nic == nullptr)
            {
                context << minstd::format(buffer, "{}: no such interface\n", name);
                return;
            }

            context << minstd::format(buffer, "{}: counting for {} s\n", name, seconds);

            const InterfaceCounters before = nic->Counters();
            const uint64_t start_ms = NowMs();

            task::Task::GetTask().SleepFor(milliseconds(seconds * 1000ULL));

            const InterfaceCounters after = nic->Counters();
            const uint64_t elapsed_us = (NowMs() - start_ms) * 1000;
            const uint64_t in = CentiMbps(after.bytes_received - before.bytes_received, elapsed_us);
            const uint64_t out = CentiMbps(after.bytes_sent - before.bytes_sent, elapsed_us);

            context << minstd::format(buffer, "{}: received {} frames, {}.{:02} Mbit/s; sent {} frames, {}.{:02} Mbit/s\n", name,
                                      after.frames_received - before.frames_received, in / 100, in % 100,
                                      after.frames_sent - before.frames_sent, out / 100, out % 100);
        }
    } // namespace

    void CLINetCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        const char *token = parser.NextToken();

        if (token == nullptr)
        {
            ShowInterfaces(context);
            ShowCounters(context);
        }
        else if (Matches(token, "up"))
        {
            Up(parser, context);
        }
        else if (Matches(token, "dhcp"))
        {
            Dhcp(parser, context);
        }
        else if (Matches(token, "down"))
        {
            Down(parser, context);
        }
        else if (Matches(token, "trace"))
        {
            Trace(parser, context);
        }
        else if (Matches(token, "blast"))
        {
            Blast(parser, context);
        }
        else if (Matches(token, "rate"))
        {
            Rate(parser, context);
        }
        else
        {
            context << "Usage: net [up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]] | dhcp INTERFACE | down INTERFACE | trace INTERFACE [show] |\n"
                       "            blast ADDRESS [SECONDS] | rate INTERFACE [SECONDS]]\n";
        }
    }

    void CLIPingCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        IPv4Address destination;
        IPv4Address::ToStringBuffer text;
        uint32_t count = DEFAULT_PING_COUNT;

        const char *target = parser.NextToken();
        const char *count_text = parser.NextToken();
        char name[DNS_NAME_BUFFER_SIZE];

        if ((target == nullptr) || ((count_text != nullptr) && !ParseCount(count_text, count)) ||
            (!IPv4Address::FromString(target, destination) && !NormalizeDnsName(target, name)))
        {
            context << "Usage: ping ADDRESS|NAME [COUNT]\n";
            return;
        }

        if (!IPv4Address::FromString(target, destination))
        {
            const ResolveResult resolved = Resolve(target, RESOLVE_TIMEOUT);

            if (resolved.state != NetworkStack::LookupState::RESOLVED)
            {
                context << minstd::format(buffer, "ping: {}: {}\n", target,
                                          (resolved.state == NetworkStack::LookupState::WAITING) ? "timed out" : ToString(resolved.state));
                return;
            }

            destination = resolved.address;
            context << minstd::format(buffer, "{} is {}\n", target, destination.ToString(text));
        }

        uint32_t received = 0;

        for (uint32_t sequence = 1; sequence <= count; sequence++)
        {
            const PingResult result = Ping(destination, static_cast<uint16_t>(sequence), PING_PAYLOAD, PING_TIMEOUT);

            switch (result.state)
            {
            case NetworkStack::EchoState::REPLIED:
                received++;
                context << minstd::format(buffer, "{} bytes from {}: seq={} time={}.{:03} ms\n", PING_PAYLOAD + 8,
                                          result.responder.ToString(text), sequence, result.round_trip_us / 1000,
                                          result.round_trip_us % 1000);
                break;

            case NetworkStack::EchoState::UNREACHABLE:
                context << minstd::format(buffer, "from {}: seq={} ICMP type {} code {}\n", result.responder.ToString(text), sequence,
                                          result.error_type, result.error_code);
                break;

            case NetworkStack::EchoState::WAITING:
                context << minstd::format(buffer, "seq={}: timed out\n", sequence);
                break;

            case NetworkStack::EchoState::FREE:
                context << minstd::format(buffer, "seq={}: too many pings at once\n", sequence);
                break;

            default:
                context << minstd::format(buffer, "seq={}: {}\n", sequence, ToString(result.state));
                break;
            }

            if (sequence < count)
            {
                task::Task::GetTask().SleepFor(PING_INTERVAL);
            }
        }

        context << minstd::format(buffer, "{}: {} sent, {} received\n", destination.ToString(text), count, received);
    }

    void CLINslookupCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        IPv4Address::ToStringBuffer text;
        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            context << "Usage: nslookup NAME\n";
            return;
        }

        const ResolveResult result = Resolve(name, RESOLVE_TIMEOUT);

        if (result.state == NetworkStack::LookupState::RESOLVED)
        {
            context << minstd::format(buffer, "{}: {}{}\n", name, result.address.ToString(text), result.cached ? " (cached)" : "");
        }
        else
        {
            context << minstd::format(buffer, "{}: {}\n", name,
                                      (result.state == NetworkStack::LookupState::WAITING) ? "timed out"
                                      : (result.state == NetworkStack::LookupState::FREE)  ? "too many lookups at once"
                                                                                          : ToString(result.state));
        }
    }
} // namespace cli::commands
