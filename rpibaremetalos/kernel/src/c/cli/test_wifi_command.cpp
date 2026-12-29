// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <bytes>
#include <format>

#include "devices/physical_timer.h"
#include "devices/wifi_chip.h"
#include "devices/wifi_proxy.h"
#include "heaps.h"
#include "net/address_conversion.h"
#include "net/network.h"
#include "services/driver_manager.h"
#include "task/tasks.h"

namespace cli::commands
{
    const CLITestWiFiCommand CLITestWiFiCommand::instance;

    namespace wifi_test
    {
        using minimaltcpip::dns_name;
        using minimaltcpip::ipv4_address;
        using minstd::chrono::milliseconds;

        //  A real network loses the odd frame, so a ping check asks for most of its echoes, not all.

        constexpr uint32_t PINGS = 5;
        constexpr uint32_t PINGS_NEEDED = 3;
        constexpr size_t PING_PAYLOAD = 56;
        constexpr milliseconds PING_TIMEOUT(2000);
        constexpr milliseconds PING_INTERVAL(200);
        constexpr milliseconds POLL_INTERVAL(100);
        constexpr milliseconds RESOLVE_TIMEOUT(8000);
        constexpr milliseconds WEB_TIMEOUT(10000);
        constexpr uint64_t LINK_WAIT_MS = 90000;            //  a driver's start, the firmware's load, a scan and a join
        constexpr uint64_t LEASE_WAIT_MS = 30000;
        constexpr uint64_t LINK_DOWN_WAIT_MS = 10000;
        constexpr uint64_t RECOVERY_WAIT_MS = 120000;
        constexpr uint32_t KILL_AFTER_PINGS = 3;

        //  Answers ping, and its name resolves wherever DNS works.

        constexpr const char *DEFAULT_NAME = "one.one.one.one";

        struct Session
        {
            CLISessionContext &context;
            uint32_t failures = 0;
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            explicit Session(CLISessionContext &session_context)
                : context(session_context)
            {
            }

            bool Check(bool ok, const char *what)
            {
                if (!ok)
                {
                    context << minstd::format(buffer, "  FAIL: {}\n", what);
                    failures++;
                }

                return ok;
            }
        };

        uint64_t NowMs()
        {
            return static_cast<uint64_t>(minstd::chrono::duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count());
        }

        void Pause(milliseconds interval)
        {
            task::Task::GetTask().SleepFor(interval);
        }

        //  Polls 'done' until it holds or 'timeout_ms' passes; the time it took, or -1.

        template <typename Condition>
        int64_t AwaitCondition(Condition done, uint64_t timeout_ms)
        {
            const uint64_t start = NowMs();

            while (!done())
            {
                if (NowMs() - start >= timeout_ms)
                {
                    return -1;
                }

                Pause(POLL_INTERVAL);
            }

            return static_cast<int64_t>(NowMs() - start);
        }

        //  As the network service has it.

        bool InterfaceUp()
        {
            const NetworkValue<NetworkInterface> nic = GetNetworkInterface(WIFI_INTERFACE_NAME);

            return nic && (nic->link_up != 0);
        }

        bool LinkUp()
        {
            return (GetWiFiLinkStatus().state == WIFI_LINK_UP) && InterfaceUp();
        }

        //  Stopped when wlan0 isn't configured by DHCP.

        NetworkDhcp DhcpNow()
        {
            return GetDhcpStatus(WIFI_INTERFACE_NAME).value_or(NetworkDhcp{});
        }

        bool Leased(const NetworkDhcp &status)
        {
            return (status.state == NETWORK_DHCP_BOUND) || (status.state == NETWORK_DHCP_RENEWING) || (status.state == NETWORK_DHCP_REBINDING);
        }

        //  Without 'required' the result is only reported: a firewall may drop every ping past the LAN.

        uint32_t CheckPings(Session &session, ipv4_address destination, const char *label, bool required = true)
        {
            uint32_t replies = 0;
            uint64_t total_us = 0;
            minstd::string_view last_failure;

            for (uint32_t sequence = 1; sequence <= PINGS; sequence++)
            {
                const PingOutcome result = Ping(destination, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);

                if (result.result_ == NetworkResult::SUCCESS)
                {
                    replies++;
                    total_us += result.round_trip_us_;
                }
                else
                {
                    last_failure = ToString(result.result_);
                }

                Pause(PING_INTERVAL);
            }

            session.context << minstd::format(session.buffer, "  {} {}: {} of {} answered", label, destination.to_string(), replies, PINGS);

            if (replies > 0)
            {
                session.context << minstd::format(session.buffer, ", {} ms on average", total_us / replies / 1000);
            }

            //  Whether the next hop never resolved or the echo went unanswered, which the count alone can't say.

            if (replies < PINGS)
            {
                session.context << minstd::format(session.buffer, "; the last unanswered one {}", last_failure);
            }

            session.context << "\n";
            if (required)
            {
                session.Check(replies >= PINGS_NEEDED, "too few pings answered");
            }
            else if (replies == 0)
            {
                session.context << "  (not a failure: a firewall may drop pings to the internet)\n";
            }

            return replies;
        }

        ipv4_address CheckLookup(Session &session, const char *name)
        {
            const LookupOutcome first = Resolve(minstd::string_view(name), RESOLVE_TIMEOUT);

            if (!session.Check(first.ipv4().has_value(), "the name didn't resolve"))
            {
                session.context << minstd::format(session.buffer, "  {}: {}\n", name, ToString(first.result_));
                return ipv4_address();
            }

            const ipv4_address address = *first.ipv4();
            const LookupOutcome again = Resolve(minstd::string_view(name), RESOLVE_TIMEOUT);

            session.context << minstd::format(session.buffer, "  {} is {} ({} quer{})\n", name, address.to_string(), first.queries_,
                                              (first.queries_ == 1) ? "y" : "ies");
            session.Check((again.queries_ == 0) && (again.ipv4() == address), "the second lookup didn't come from the cache");

            return address;
        }

        //  Pings 'peer', killing or swapping the driver a few pings in, until pings are answered again.  Either way the
        //      chip is power-cycled: the successor joins the network again and wlan0 keeps its lease.  A peer that doesn't answer
        //      pings can't show that, so then only the driver, the link and the lease are waited for.

        typedef enum class Replacement : uint32_t
        {
            KILL = 0,
            SWAP,
        } Replacement;

        void CheckDriverReplaced(Session &session, ipv4_address peer, bool peer_answers, const NetworkDhcp &before, Replacement how)
        {
            const minstd::string_view replaced((how == Replacement::SWAP) ? "swapped" : "killed");
            const uint32_t swaps = GetDriverStatus(DriverId::WIFI).swaps;
            const uint32_t killed = GetDriverStatus(DriverId::WIFI).process_id;
            const uint64_t start = NowMs();
            uint64_t killed_ms = 0;
            uint32_t lost = 0;
            bool recovered = false;

            for (uint32_t sequence = 1; NowMs() - start < RECOVERY_WAIT_MS; sequence++)
            {
                if (sequence == KILL_AFTER_PINGS + 1)
                {
                    if (how == Replacement::SWAP)
                    {
                        session.Check(SwapDriver(DriverId::WIFI), "the swap was refused");
                    }
                    else
                    {
                        RestartDriver(DriverId::WIFI);
                    }

                    killed_ms = NowMs();

                    session.Check(AwaitCondition([&]()
                                                 { return !InterfaceUp(); },
                                                 LINK_DOWN_WAIT_MS) >= 0,
                                  "wlan0's link stayed up after the driver was replaced");
                }

                if (!peer_answers)
                {
                    if ((killed_ms != 0) && (GetDriverStatus(DriverId::WIFI).process_id != killed) && LinkUp() && Leased(DhcpNow()))
                    {
                        recovered = true;
                        break;
                    }

                    Pause(PING_INTERVAL);
                    continue;
                }

                const PingOutcome result = Ping(peer, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);
                const bool answered = result.result_ == NetworkResult::SUCCESS;

                if ((killed_ms != 0) && answered)
                {
                    recovered = true;
                    break;
                }

                lost += ((killed_ms != 0) && !answered) ? 1 : 0;
                Pause((killed_ms != 0) ? milliseconds(500) : PING_INTERVAL);
            }

            const DriverStatus driver = GetDriverStatus(DriverId::WIFI);
            const NetworkDhcp after = DhcpNow();

            //  The driver, link and lease are checked even when pings never came back, so a restart is judged apart
            //      from the frames.

            if (!session.Check(recovered, peer_answers ? "pings never came back after the driver was replaced"
                                                       : "the link and the lease never came back after the driver was replaced"))
            {
                session.context << minstd::format(session.buffer, "  driver {} {} mid-ping; driver {} running, link {}\n", killed, replaced,
                                                  driver.process_id, LinkUp() ? "up" : "down");
            }
            else if (peer_answers)
            {
                session.context << minstd::format(session.buffer, "  driver {} {} mid-ping; driver {} answering {} ms later, {} ping(s) lost\n",
                                                  killed, replaced, driver.process_id, NowMs() - killed_ms, lost);
            }
            else
            {
                session.context << minstd::format(session.buffer, "  driver {} {}; driver {} has the link up {} ms later, and no pings to go by\n",
                                                  killed, replaced, driver.process_id, NowMs() - killed_ms);
            }

            session.Check((driver.process_id != 0) && (driver.process_id != killed), "the same driver is still running");
            session.Check(driver.swaps == swaps + ((how == Replacement::SWAP) ? 1 : 0), "the driver wasn't swapped, or was when killed");
            session.Check(LinkUp(), "the link isn't up");
            session.Check(Leased(after) && (Ipv4From(after.address) == Ipv4From(before.address)), "wlan0 didn't keep its lease");

            if (recovered && peer_answers)
            {
                CheckPings(session, peer, "ping after the restart");
            }
        }

        //  The WiFi driver keeps the network joined for the next service.  A swapped one passes its lease on, and the kernel tells the
        //      successor of a killed one to ask for another.

        void CheckServiceReplaced(Session &session, ipv4_address peer, bool peer_answers, Replacement how)
        {
            const minstd::string_view replaced((how == Replacement::SWAP) ? "swapped" : "killed");
            const DriverStatus before = GetDriverStatus(DriverId::NETWORK);
            const uint32_t driver = GetDriverStatus(DriverId::WIFI).process_id;
            const int64_t acquired = DhcpNow().acquired;

            if (how == Replacement::SWAP)
            {
                session.Check(SwapDriver(DriverId::NETWORK), "the service's swap was refused");
            }
            else
            {
                RestartDriver(DriverId::NETWORK);
            }

            const int64_t lease_ms = AwaitCondition([&]()
                                                    {
                                                        const DriverStatus now = GetDriverStatus(DriverId::NETWORK);

                                                        return (now.process_id != before.process_id) && ((how == Replacement::KILL) || (now.swaps != before.swaps)) &&
                                                               InterfaceUp() && Leased(DhcpNow());
                                                    },
                                                    LEASE_WAIT_MS);

            if (session.Check(lease_ms >= 0, "no lease under a new network service"))
            {
                session.context << minstd::format(session.buffer, "  network service {} {}: {} leased under a new one {} ms later\n", before.process_id, replaced,
                                                  Ipv4From(DhcpNow().address).to_string(), lease_ms);
            }

            session.Check((how == Replacement::KILL) || (DhcpNow().acquired == acquired), "the swapped service didn't keep its lease");
            session.Check(GetDriverStatus(DriverId::NETWORK).swaps == before.swaps + ((how == Replacement::SWAP) ? 1 : 0), "the service wasn't swapped, or was when killed");
            session.Check(GetDriverStatus(DriverId::WIFI).process_id == driver, "the WiFi driver was restarted with the service");

            if (peer_answers)
            {
                CheckPings(session, peer, "ping from the new service");
            }
        }

        //  A web server's answer to the name, which a firewall may prevent.

        void ShowWebServer(Session &session, minstd::string_view name)
        {
            //  Some servers close without an answer if the request has no Host.

            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> request;
            minstd::byte_buffer<MAX_CLI_COMMAND_LENGTH> bytes;

            minstd::format(request, "HEAD / HTTP/1.0\r\nHost: {}\r\n\r\n", name);

            for (size_t i = 0; i < request.length(); i++)
            {
                bytes.append(static_cast<uint8_t>(request[i]));
            }

            const TcpReplyResult reply = TcpExchange(name, minimaltcpip::tcp_port(80), bytes.view(), WEB_TIMEOUT, __os_dynamic_heap_resource);

            if (reply)
            {
                session.context << minstd::format(session.buffer, "  {} port 80: {} bytes back\n", name, (*reply)->length());
            }
            else
            {
                session.context << minstd::format(session.buffer, "  {} port 80: {} (not a failure: a firewall may prevent it)\n", name, ToString(reply.result_code()));
            }
        }
    } // namespace wifi_test

    void CLITestWiFiCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        using namespace wifi_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        const char *name = nullptr;
        ipv4_address peer;

        //  An address is the host to ping, anything else the name to look up, in either order.

        for (const char *token = parser.NextToken(); token != nullptr; token = parser.NextToken())
        {
            const ipv4_address::parse_result address = ipv4_address::from_string(minstd::string_view(token));

            if (address && peer.is_unspecified() && !address->is_unspecified())
            {
                peer = *address;
            }
            else if ((name == nullptr) && dns_name::parse(minstd::string_view(token)))
            {
                name = token;
            }
            else
            {
                context << minstd::format(buffer, "'{}' is not an address, or a name to look up\n", token);
                context << "Usage: test wifi [PEER] [NAME]: PEER an address that answers pings, the gateway by default\n";
                return;
            }
        }

        context << "\ntest wifi: the joined network's link, DHCP, ping and DNS, then the driver, swapped and killed mid-ping, and the network service, likewise\n";

        if (!WiFiPresent())
        {
            context << "test wifi: no WiFi chip here\n";
            return;
        }

        Session session(context);
        NetworkDhcp lease = {};

        name = (name != nullptr) ? name : DEFAULT_NAME;

        const WiFiLinkStatus wanted = GetWiFiLinkStatus();

        if (!wanted.wanted)
        {
            context << "FAIL: wifi test -- no network to join: put one in /wifi.txt, or `wifi join` one\n";
            return;
        }

        const int64_t link_ms = AwaitCondition([&]()
                                               { return LinkUp(); },
                                               LINK_WAIT_MS);

        if (session.Check(link_ms >= 0, "the link didn't come up"))
        {
            context << minstd::format(session.buffer, "  link up on '{}' after {} ms\n", wanted.ssid, link_ms);

            const int64_t lease_ms = AwaitCondition([&]()
                                                    {
                                                        lease = DhcpNow();
                                                        return Leased(lease); },
                                                    LEASE_WAIT_MS);

            if (session.Check(lease_ms >= 0, "no DHCP lease"))
            {
                const ipv4_address gateway = Ipv4From(lease.gateway);

                context << minstd::format(session.buffer, "  lease {}/{}, gateway {}, DNS {}, for {} s, after {} ms\n",
                                          Ipv4From(lease.address).to_string(), lease.prefix_length, gateway.to_string(), Ipv4From(lease.dns_server).to_string(),
                                          lease.lease_seconds, lease_ms);

                if (session.Check(!gateway.is_unspecified(), "the lease names no gateway"))
                {
                    //  Some routers answer no pings at all, so another host can stand in for the gateway.

                    peer = peer.is_unspecified() ? gateway : peer;

                    const bool peer_answers = (CheckPings(session, peer, (peer == gateway) ? "ping gateway" : "ping") != 0);

                    if (!peer_answers)
                    {
                        context << minstd::format(session.buffer, "  {} answered no pings: if it never does, give `test wifi` the "
                                                                  "address of a host that does\n",
                                                  peer.to_string());
                    }

                    const ipv4_address remote = CheckLookup(session, name);

                    if (!remote.is_unspecified())
                    {
                        CheckPings(session, remote, "ping", false);
                        ShowWebServer(session, minstd::string_view(name));
                    }

                    CheckDriverReplaced(session, peer, peer_answers, lease, Replacement::SWAP);
                    CheckDriverReplaced(session, peer, peer_answers, lease, Replacement::KILL);
                    CheckServiceReplaced(session, peer, peer_answers, Replacement::SWAP);
                    CheckServiceReplaced(session, peer, peer_answers, Replacement::KILL);
                }
            }
        }

        if (session.failures == 0)
        {
            context << "PASS: wifi test\n";
        }
        else
        {
            context << minstd::format(session.buffer, "FAIL: wifi test -- {} check(s) failed\n", session.failures);
        }
    }
} // namespace cli::commands
