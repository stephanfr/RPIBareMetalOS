// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/net_command.h"

#include <format>
#include <string.h>

#include <minimaltcpip.h>

#include "devices/physical_timer.h"
#include "heaps.h"
#include "net/network.h"
#include "task/tasks.h"

namespace cli::commands
{
    const CLINetCommand CLINetCommand::instance;
    const CLIPingCommand CLIPingCommand::instance;
    const CLINslookupCommand CLINslookupCommand::instance;

    namespace
    {
        using minimaltcpip::arp_cache;
        using minimaltcpip::arp_packet;
        using minimaltcpip::byte_buffer;
        using minimaltcpip::byte_view;
        using minimaltcpip::dhcp_client;
        using minimaltcpip::dhcp_message;
        using minimaltcpip::dns_name;
        using minimaltcpip::ethernet_frame;
        using minimaltcpip::ethernet_header;
        using minimaltcpip::frame_trace;
        using minimaltcpip::icmp_message;
        using minimaltcpip::interface_counters;
        using minimaltcpip::ipv4_address;
        using minimaltcpip::ipv4_header;
        using minimaltcpip::network_interface;
        using minimaltcpip::network_stack;
        using minimaltcpip::udp_datagram;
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
        constexpr minimaltcpip::udp_port DISCARD_PORT(9);
        constexpr size_t BLAST_PAYLOAD = 1472;      //  a 1514-byte frame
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

        uint64_t NowMs()
        {
            return static_cast<uint64_t>(minstd::chrono::duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count());
        }

        //  Seconds from now until 'deadline_ms', for a lease's times.

        int64_t SecondsUntil(minimaltcpip::stack_time deadline)
        {
            const minimaltcpip::stack_time now = StackNow();

            return (deadline > now) ? minstd::chrono::duration_cast<minstd::chrono::seconds>(deadline - now).count() : 0;
        }

        void ShowDhcp(CLISessionContext &context, minstd::string_view name)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const DhcpStatusResult dhcp = GetDhcpStatus(name);

            if (!dhcp)
            {
                return;
            }

            const network_stack::dhcp_status &status = *dhcp;

            if (status.lease_.ip_address_.is_unspecified())
            {
                if ((status.state_ == dhcp_client::client_state::SELECTING) || (status.state_ == dhcp_client::client_state::REQUESTING))
                {
                    context << minstd::format(buffer, "  dhcp {}, {} discover(s) sent\n", dhcp_client::to_string(status.state_), status.statistics_.discovers_);
                }
                else
                {
                    context << minstd::format(buffer, "  dhcp {}\n", dhcp_client::to_string(status.state_));
                }

                return;
            }

            if (status.lease_.lease_seconds_ == dhcp_message::INFINITE_LEASE)
            {
                context << minstd::format(buffer, "  dhcp {}, server {}, lease infinite\n", dhcp_client::to_string(status.state_),
                                          status.lease_.server_.to_string());
                return;
            }

            context << minstd::format(buffer, "  dhcp {}, server {}, lease {} s, renew in {} s, expires in {} s\n", dhcp_client::to_string(status.state_),
                                      status.lease_.server_.to_string(), status.lease_.lease_seconds_, SecondsUntil(status.lease_.renew_),
                                      SecondsUntil(status.lease_.expires_));
        }

        //  A static address not yet in use; DHCP shows its own check.

        void ShowAddressCheck(CLISessionContext &context, minstd::string_view name)
        {
            const AddressStatusResult status = GetAddressStatus(name);
            const DhcpStatusResult dhcp = GetDhcpStatus(name);

            if (!status || dhcp)
            {
                return;
            }

            if (*status == network_stack::address_state::CHECKING)
            {
                context << "  address being checked with ARP\n";
            }
            else if (*status == network_stack::address_state::CONFLICT)
            {
                context << "  address conflict: another host has it\n";
            }
        }

        void ShowInterfaces(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            for (uint32_t i = 0; i < NetworkInterfaceCount(); i++)
            {
                network_interface &nic = *GetNetworkInterface(i);

                const interface_counters counters = nic.counters();
                const minstd::optional<uint32_t> mtu = nic.mtu();
                minstd::fixed_string<16> mtu_text("unknown");

                if (mtu)
                {
                    minstd::format(mtu_text, "{}", *mtu);
                }

                context << minstd::format(buffer, "{}: link {}, MAC {}, MTU {}\n", nic.name(), nic.link_up() ? "up" : "down",
                                          nic.address().to_string(), mtu_text);
                context << minstd::format(buffer, "  {} frames ({} bytes) received, {} ({} bytes) sent\n", counters.frames_received_,
                                          counters.bytes_received_, counters.frames_sent_, counters.bytes_sent_);

                const ConfigurationResult configured = GetNetworkInterfaceConfiguration(nic.name());

                if (!configured && (configured.result_code() != NetworkResult::NO_ADDRESS))
                {
                    context << "  not configured\n";
                    continue;
                }

                ShowDhcp(context, nic.name());

                if (!configured)
                {
                    ShowAddressCheck(context, nic.name());
                    continue;
                }

                const network_stack::configuration &configuration = *configured;

                context << minstd::format(buffer, "  inet {}/{}, gateway {}, DNS {}\n", configuration.ip_address_.to_string(),
                                          configuration.prefix_length_,
                                          configuration.gateway_ip_address_.is_unspecified() ? "none" : configuration.gateway_ip_address_.to_string(),
                                          configuration.dns_server_ip_address_.is_unspecified() ? "none" : configuration.dns_server_ip_address_.to_string());

                const NeighboursResult neighbours = GetNeighbours(nic.name());

                for (uint32_t n = 0; neighbours && (n < neighbours->count_); n++)
                {
                    const arp_cache::entry &neighbour = neighbours->entries_[n];
                    const bool resolved = (neighbour.state_ == arp_cache::entry_state::RESOLVED);

                    context << minstd::format(buffer, "  neighbour {:<16} {}\n", neighbour.ip_address_.to_string(),
                                              resolved ? neighbour.mac_address_.to_string() : "(resolving)");
                }
            }
        }

        void ShowCounters(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            context << "counters:\n";

            for (uint32_t i = 0; i < static_cast<uint32_t>(network_stack::counter::COUNT); i++)
            {
                const network_stack::counter counter = static_cast<network_stack::counter>(i);

                context << minstd::format(buffer, "  {:<24} {}\n", network_stack::to_string(counter), GetNetworkCounter(counter));
            }
        }

        void Up(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();
            const char *prefix = parser.NextToken();
            const char *gateway = parser.NextToken();
            const char *dns = parser.NextToken();
            const ipv4_address::prefix_parse_result address = ipv4_address::from_prefix_string(minstd::string_view(prefix));
            const ipv4_address::parse_result gateway_address = ipv4_address::from_string(minstd::string_view(gateway));
            const ipv4_address::parse_result dns_address = ipv4_address::from_string(minstd::string_view(dns));

            if ((name == nullptr) || !address || ((gateway != nullptr) && !gateway_address) || ((dns != nullptr) && !dns_address))
            {
                context << "Usage: net up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]]\n";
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

            const NetworkResult result = ConfigureNetworkInterface(minstd::string_view(name), configuration);

            context << minstd::format(buffer, "{}: {}\n", name,
                                      (result == NetworkResult::SUCCESS) ? "configured, checking the address with ARP" : ToString(result));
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

            const NetworkResult result = StartDhcp(minstd::string_view(name));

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

            const NetworkResult result = DeconfigureNetworkInterface(minstd::string_view(name));

            context << minstd::format(buffer, "{}: {}\n", name, (result == NetworkResult::SUCCESS) ? "deconfigured" : ToString(result));
        }

        //  An IPv4 packet as the stack would judge it, so a dropped one shows why.  The frame has its whole length, but
        //      only its first 'captured' bytes are the packet's; the rest are zeros.

        void DescribeIPv4(CLISessionContext &context, const ethernet_frame &frame, size_t captured)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const ipv4_header::parse_result header = ipv4_header::parse(frame);

            if (!header)
            {
                const byte_view data = frame.payload();

                context << minstd::format(buffer, "IPv4, malformed: {}; header", ipv4_header::to_string(header.error()));

                for (size_t i = 0; (i < ipv4_header::SIZE) && (ethernet_header::SIZE + i < captured); i++)
                {
                    context << minstd::format(buffer, " {:02x}", static_cast<uint32_t>(data[i]));
                }

                return;
            }

            context << minstd::format(buffer, "IPv4 {} > {}, ttl {}, length {}", header->source().to_string(),
                                      header->destination().to_string(), static_cast<uint32_t>(header->ttl()), header->total_length());

            const byte_view payload = header->payload();
            const size_t payload_offset = ethernet_header::SIZE + header->header_length();
            const size_t held = (captured > payload_offset) ? captured - payload_offset : 0;

            if (header->is_fragment())
            {
                context << ", a fragment";
            }
            else if ((header->protocol() == ipv4_header::PROTOCOL_ICMP) && (held >= icmp_message::HEADER_SIZE))
            {
                const bool echo = (payload[0] == icmp_message::ECHO_REQUEST) || (payload[0] == icmp_message::ECHO_REPLY);

                context << minstd::format(buffer, ", ICMP type {} code {}", static_cast<uint32_t>(payload[0]), static_cast<uint32_t>(payload[1]));

                if (echo)
                {
                    context << minstd::format(buffer, " id {:#x} seq {}", static_cast<uint32_t>(payload.be16(4)), static_cast<uint32_t>(payload.be16(6)));
                }
            }
            else if ((header->protocol() == ipv4_header::PROTOCOL_UDP) && (held >= udp_datagram::HEADER_SIZE))
            {
                context << minstd::format(buffer, ", UDP {} > {}", static_cast<uint32_t>(payload.be16(0)), static_cast<uint32_t>(payload.be16(2)));
            }
            else
            {
                context << minstd::format(buffer, ", protocol {}", static_cast<uint32_t>(header->protocol()));
            }
        }

        void ShowTrace(CLISessionContext &context, const network_interface &nic)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            uint32_t index = 0;

            for (;; index++)
            {
                const network_interface::trace_result traced = nic.traced_frame(index);

                if (!traced)
                {
                    break;
                }

                const frame_trace &frame = *traced;
                const size_t captured = frame.bytes_.length();
                byte_buffer<ethernet_frame::CAPACITY> padded(frame.bytes_.view());

                padded.append_zeros(frame.length_ - captured);

                const ethernet_frame copy(padded.view());

                const ethernet_header::parse_result header = ethernet_header::parse(copy);

                if (!header)
                {
                    context << minstd::format(buffer, "{:>3} {} {} bytes: Ethernet, {}\n", index + 1, frame.outbound_ ? "out" : "in ",
                                              static_cast<uint32_t>(frame.length_), ethernet_header::to_string(header.error()));
                    continue;
                }

                context << minstd::format(buffer, "{:>3} {} {} > {}, {} bytes: ", index + 1, frame.outbound_ ? "out" : "in ",
                                          header->source().to_string(), header->destination().to_string(),
                                          static_cast<uint32_t>(frame.length_));

                if (header->ethertype() == ethernet_header::ETHERTYPE_IPV4)
                {
                    DescribeIPv4(context, copy, captured);
                }
                else if (header->ethertype() == ethernet_header::ETHERTYPE_ARP)
                {
                    const arp_packet::parse_result arp = arp_packet::parse(copy);

                    if (!arp)
                    {
                        context << minstd::format(buffer, "ARP, malformed: {}", arp_packet::to_string(arp.error()));
                    }
                    else
                    {
                        context << minstd::format(buffer, "ARP {} {}", (arp->operation() == arp_packet::REQUEST) ? "who has" : "reply,",
                                                  (arp->operation() == arp_packet::REQUEST) ? arp->target_address().to_string()
                                                                                           : arp->sender_address().to_string());

                        if (arp->operation() != arp_packet::REQUEST)
                        {
                            context << minstd::format(buffer, " is at {}", arp->sender_hardware().to_string());
                        }
                    }
                }
                else
                {
                    context << minstd::format(buffer, "ethertype {:#06x}", static_cast<uint32_t>(header->ethertype()));
                }

                context << "\n";
            }

            context << minstd::format(buffer, "{}: {} frame(s) traced\n", nic.name(), index);
        }

        void Trace(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();
            const char *action = parser.NextToken();

            if ((name == nullptr) || ((action != nullptr) && !Matches(action, "show")))
            {
                context << "Usage: net trace INTERFACE [show]\n";
                return;
            }

            const NetworkInterfaceResult nic = FindNetworkInterface(minstd::string_view(name));

            if (!nic)
            {
                context << minstd::format(buffer, "{}: no such interface\n", name);
            }
            else if (action != nullptr)
            {
                ShowTrace(context, *nic);
            }
            else if (nic->start_trace())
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
            const ipv4_address::parse_result parsed = ipv4_address::from_string(minstd::string_view(parser.NextToken()));
            uint32_t seconds;

            if (!parsed || !ParseSeconds(parser.NextToken(), seconds))
            {
                context << "Usage: net blast ADDRESS [SECONDS]\n";
                return;
            }

            const ipv4_address destination = *parsed;

            context << minstd::format(buffer, "{}: {} s of {}-byte UDP datagrams to port {}\n", destination.to_string(), seconds,
                                      BLAST_PAYLOAD, DISCARD_PORT.value());

            const UdpBlastResult result = UdpBlast(destination, DISCARD_PORT, BLAST_PAYLOAD, milliseconds(seconds * 1000ULL));

            if (result.state_ != UdpResultCode::SUCCESS)
            {
                context << minstd::format(buffer, "{}: {}\n", destination.to_string(),
                                          (result.state_ == UdpResultCode::NO_ROUTE) ? "no route, or no ARP reply" : ToString(result.state_));
                return;
            }

            const uint64_t rate = CentiMbps(result.datagrams_ * BLAST_PAYLOAD, result.elapsed_us_);

            context << minstd::format(buffer, "{} datagrams in {} ms: {}.{:02} Mbit/s of UDP payload; the ring was full {} time(s)\n",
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

        //  Sends TEXT, finishes, and shows what came back before the peer finished too.

        void Tcp(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const ipv4_address::parse_result parsed = ipv4_address::from_string(minstd::string_view(parser.NextToken()));
            const minstd::optional<minimaltcpip::tcp_port> port = ParsePort(minstd::string_view(parser.NextToken()));
            const minstd::string_view text(parser.NextToken());

            if (!parsed || !port || text.empty())
            {
                context << "Usage: net tcp ADDRESS PORT TEXT\n";
                return;
            }

            byte_buffer<MAX_CLI_COMMAND_LENGTH> request;

            for (size_t i = 0; i < text.size(); i++)
            {
                request.append(static_cast<uint8_t>(text[i]));
            }

            const TcpReplyResult reply = TcpExchange({.ip_address_ = *parsed, .port_ = *port}, request.view(), TCP_EXCHANGE_TIMEOUT, __os_dynamic_heap_resource);

            if (!reply)
            {
                context << minstd::format(buffer, "{}:{}: {}\n", parsed->to_string(), port->value(), ToString(reply.result_code()));
                return;
            }

            const minimaltcpip::byte_view received = (*reply)->view();
            minstd::fixed_string<TCP_SHOWN + 1> shown;

            for (size_t i = 0; (i < received.length()) && (i < TCP_SHOWN); i++)
            {
                const uint8_t byte = received[i];

                shown.push_back(((byte >= ' ') && (byte < 0x7F)) ? static_cast<char>(byte) : '.');
            }

            context << minstd::format(buffer, "{}:{}: {} bytes sent, {} back: {}\n", parsed->to_string(), port->value(), request.length(),
                                      received.length(), shown);
        }

        void TcpBlastCommand(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const ipv4_address::parse_result parsed = ipv4_address::from_string(minstd::string_view(parser.NextToken()));
            const minstd::optional<minimaltcpip::tcp_port> port = ParsePort(minstd::string_view(parser.NextToken()));
            uint32_t seconds;

            if (!parsed || !port || !ParseSeconds(parser.NextToken(), seconds))
            {
                context << "Usage: net tcpblast ADDRESS PORT [SECONDS]\n";
                return;
            }

            context << minstd::format(buffer, "{}:{}: {} s of TCP\n", parsed->to_string(), port->value(), seconds);

            const TcpTransferResult result = TcpBlast({.ip_address_ = *parsed, .port_ = *port}, milliseconds(seconds * 1000ULL));

            if (result.connections_ == 0)
            {
                context << minstd::format(buffer, "{}:{}: {}\n", parsed->to_string(), port->value(), ToString(result.state_));
                return;
            }

            if (result.state_ != TcpResultCode::SUCCESS)
            {
                context << minstd::format(buffer, "{}:{}: {}, after {} bytes\n", parsed->to_string(), port->value(), ToString(result.state_),
                                          result.bytes_);
                return;
            }

            const uint64_t rate = CentiMbps(result.bytes_, result.elapsed_us_);

            context << minstd::format(buffer, "{} bytes in {} ms, all acknowledged: {}.{:02} Mbit/s\n", result.bytes_, result.elapsed_us_ / 1000,
                                      rate / 100, rate % 100);
        }

        void TcpSinkCommand(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const minstd::optional<minimaltcpip::tcp_port> port = ParsePort(minstd::string_view(parser.NextToken()));
            uint32_t seconds;

            if (!port || !ParseSeconds(parser.NextToken(), seconds))
            {
                context << "Usage: net tcpsink PORT [SECONDS]\n";
                return;
            }

            context << minstd::format(buffer, "port {}: listening for {} s\n", port->value(), seconds);

            const TcpTransferResult result = TcpSink(*port, milliseconds(seconds * 1000ULL));

            if (result.state_ != TcpResultCode::SUCCESS)
            {
                context << minstd::format(buffer, "port {}: {}\n", port->value(), ToString(result.state_));
                return;
            }

            const uint64_t rate = CentiMbps(result.bytes_, result.elapsed_us_);

            context << minstd::format(buffer, "{} connection(s), {} bytes in {} ms: {}.{:02} Mbit/s\n", result.connections_, result.bytes_,
                                      result.elapsed_us_ / 1000, rate / 100, rate % 100);
        }

        void Rate(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();
            uint32_t seconds;

            if ((name == nullptr) || !ParseSeconds(parser.NextToken(), seconds))
            {
                context << "Usage: net rate INTERFACE [SECONDS]\n";
                return;
            }

            const NetworkInterfaceResult nic = FindNetworkInterface(minstd::string_view(name));

            if (!nic)
            {
                context << minstd::format(buffer, "{}: no such interface\n", name);
                return;
            }

            context << minstd::format(buffer, "{}: counting for {} s\n", name, seconds);

            const interface_counters before = nic->counters();
            const uint64_t start_ms = NowMs();

            task::Task::GetTask().SleepFor(milliseconds(seconds * 1000ULL));

            const interface_counters after = nic->counters();
            const uint64_t elapsed_us = (NowMs() - start_ms) * 1000;
            const uint64_t in = CentiMbps(after.bytes_received_ - before.bytes_received_, elapsed_us);
            const uint64_t out = CentiMbps(after.bytes_sent_ - before.bytes_sent_, elapsed_us);

            context << minstd::format(buffer, "{}: received {} frames, {}.{:02} Mbit/s; sent {} frames, {}.{:02} Mbit/s\n", name,
                                      after.frames_received_ - before.frames_received_, in / 100, in % 100,
                                      after.frames_sent_ - before.frames_sent_, out / 100, out % 100);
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
        else if (Matches(token, "tcp"))
        {
            Tcp(parser, context);
        }
        else if (Matches(token, "tcpblast"))
        {
            TcpBlastCommand(parser, context);
        }
        else if (Matches(token, "tcpsink"))
        {
            TcpSinkCommand(parser, context);
        }
        else
        {
            context << "Usage: net [up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]] | dhcp INTERFACE | down INTERFACE | trace INTERFACE [show] |\n"
                       "            blast ADDRESS [SECONDS] | rate INTERFACE [SECONDS] | tcp ADDRESS PORT TEXT |\n"
                       "            tcpblast ADDRESS PORT [SECONDS] | tcpsink PORT [SECONDS]]\n";
        }
    }

    void CLIPingCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        ipv4_address destination;
        uint32_t count = DEFAULT_PING_COUNT;

        const char *target = parser.NextToken();
        const char *count_text = parser.NextToken();
        const ipv4_address::parse_result literal = ipv4_address::from_string(minstd::string_view(target));

        if ((target == nullptr) || ((count_text != nullptr) && !ParseCount(count_text, count)) ||
            (!literal && !dns_name::parse(minstd::string_view(target))))
        {
            context << "Usage: ping ADDRESS|NAME [COUNT]\n";
            return;
        }

        if (literal)
        {
            destination = *literal;
        }
        else
        {
            const ResolveResult resolved = Resolve(minstd::string_view(target), RESOLVE_TIMEOUT);

            if (!resolved || !resolved->address_)
            {
                context << minstd::format(buffer, "ping: {}: {}\n", target, ToString(resolved));
                return;
            }

            destination = *resolved->address_;
            context << minstd::format(buffer, "{} is {}\n", target, destination.to_string());
        }

        uint32_t received = 0;

        for (uint32_t sequence = 1; sequence <= count; sequence++)
        {
            const PingResult result = Ping(destination, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);

            if (result && (result->state_ == network_stack::echo_state::REPLIED))
            {
                received++;
                context << minstd::format(buffer, "{} bytes from {}: seq={} time={}.{:03} ms\n", PING_PAYLOAD + 8,
                                          result->responder_.to_string(), sequence, result->round_trip_us_ / 1000,
                                          result->round_trip_us_ % 1000);
            }
            else if (result && (result->state_ == network_stack::echo_state::UNREACHABLE))
            {
                context << minstd::format(buffer, "from {}: seq={} ICMP type {} code {}\n", result->responder_.to_string(), sequence,
                                          result->error_type_, result->error_code_);
            }
            else
            {
                context << minstd::format(buffer, "seq={}: {}\n", sequence, ToString(result));
            }

            if (sequence < count)
            {
                task::Task::GetTask().SleepFor(PING_INTERVAL);
            }
        }

        context << minstd::format(buffer, "{}: {} sent, {} received\n", destination.to_string(), count, received);
    }

    void CLINslookupCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            context << "Usage: nslookup NAME\n";
            return;
        }

        const ResolveResult result = Resolve(minstd::string_view(name), RESOLVE_TIMEOUT);

        if (result && result->address_)
        {
            context << minstd::format(buffer, "{}: {}{}\n", name, result->address_->to_string(), result->cached_ ? " (cached)" : "");
        }
        else
        {
            context << minstd::format(buffer, "{}: {}\n", name, ToString(result));
        }
    }
} // namespace cli::commands
