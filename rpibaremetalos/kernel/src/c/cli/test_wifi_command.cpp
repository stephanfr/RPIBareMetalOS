// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <format>

#include "devices/physical_timer.h"
#include "devices/wifi_chip.h"
#include "devices/wifi_proxy.h"
#include "net/network.h"
#include "net/ring_network_interface.h"
#include "services/driver_manager.h"
#include "task/tasks.h"

namespace cli::commands
{
    const CLITestWiFiCommand CLITestWiFiCommand::instance;

    namespace wifi_test
    {
        using minstd::chrono::milliseconds;
        using EchoState = NetworkStack::EchoState;
        using State = DhcpClient::State;

        //  A real network loses the odd frame, so a ping check asks for most of its echoes, not all.

        constexpr uint32_t PINGS = 5;
        constexpr uint32_t PINGS_NEEDED = 3;
        constexpr size_t PING_PAYLOAD = 56;
        constexpr milliseconds PING_TIMEOUT(2000);
        constexpr milliseconds PING_INTERVAL(200);
        constexpr milliseconds POLL_INTERVAL(100);
        constexpr milliseconds RESOLVE_TIMEOUT(8000);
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
            RingNetworkInterface &nic;
            uint32_t failures = 0;
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            Session(CLISessionContext &session_context, RingNetworkInterface &interface)
                : context(session_context),
                  nic(interface)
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

        bool LinkUp(Session &session)
        {
            return (GetWiFiLinkStatus().state == WIFI_LINK_UP) && session.nic.LinkUp();
        }

        bool Leased(NetworkStack::DhcpStatus &status)
        {
            return GetDhcpStatus(WIFI_INTERFACE_NAME, status) &&
                   ((status.state == State::BOUND) || (status.state == State::RENEWING) || (status.state == State::REBINDING));
        }

        //  Without 'required' the result is only reported: a firewall may drop every ping past the LAN.

        uint32_t CheckPings(Session &session, IPv4Address destination, const char *label, bool required = true)
        {
            IPv4Address::ToStringBuffer text;
            uint32_t replies = 0;
            uint64_t total_us = 0;
            EchoState last_failure = EchoState::REPLIED;

            for (uint32_t sequence = 1; sequence <= PINGS; sequence++)
            {
                const PingResult result = Ping(destination, static_cast<uint16_t>(sequence), PING_PAYLOAD, PING_TIMEOUT);

                if (result.state == EchoState::REPLIED)
                {
                    replies++;
                    total_us += result.round_trip_us;
                }
                else
                {
                    last_failure = result.state;
                }

                Pause(PING_INTERVAL);
            }

            session.context << minstd::format(session.buffer, "  {} {}: {} of {} answered", label, destination.ToString(text), replies, PINGS);

            if (replies > 0)
            {
                session.context << minstd::format(session.buffer, ", {} ms on average", total_us / replies / 1000);
            }

            //  Whether the next hop never resolved or the echo went unanswered, which the count alone can't say.

            if (replies < PINGS)
            {
                session.context << minstd::format(session.buffer, "; the last unanswered one {}",
                                                  (last_failure == EchoState::WAITING) ? "timed out" : ToString(last_failure));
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

        IPv4Address CheckLookup(Session &session, const char *name)
        {
            IPv4Address::ToStringBuffer text;
            const ResolveResult first = Resolve(name, RESOLVE_TIMEOUT);

            if (!session.Check(first.state == NetworkStack::LookupState::RESOLVED, "the name didn't resolve"))
            {
                session.context << minstd::format(session.buffer, "  {}: {}\n", name,
                                                  (first.state == NetworkStack::LookupState::WAITING) ? "timed out" : ToString(first.state));
                return IPv4Address();
            }

            const ResolveResult again = Resolve(name, RESOLVE_TIMEOUT);

            session.context << minstd::format(session.buffer, "  {} is {} ({} quer{})\n", name, first.address.ToString(text), first.queries,
                                              (first.queries == 1) ? "y" : "ies");
            session.Check((again.state == NetworkStack::LookupState::RESOLVED) && again.cached && (again.address == first.address),
                          "the second lookup didn't come from the cache");

            return first.address;
        }

        //  Pings 'peer', killing the driver a few pings in, until pings are answered again.  The successor joins the
        //      network again and wlan0 keeps its lease.

        void CheckDriverKilled(Session &session, IPv4Address peer, const NetworkStack::DhcpStatus &before)
        {
            const uint32_t killed = GetDriverStatus(DriverId::WIFI).process_id;
            const uint64_t start = NowMs();
            uint64_t killed_ms = 0;
            uint32_t lost = 0;
            bool recovered = false;

            for (uint32_t sequence = 1; NowMs() - start < RECOVERY_WAIT_MS; sequence++)
            {
                if (sequence == KILL_AFTER_PINGS + 1)
                {
                    RestartDriver(DriverId::WIFI);
                    killed_ms = NowMs();

                    session.Check(AwaitCondition([&]()
                                                 { return !session.nic.LinkUp(); },
                                                 LINK_DOWN_WAIT_MS) >= 0,
                                  "wlan0's link stayed up after the driver was killed");
                }

                const bool answered = (Ping(peer, static_cast<uint16_t>(sequence), PING_PAYLOAD, PING_TIMEOUT).state == EchoState::REPLIED);

                if ((killed_ms != 0) && answered)
                {
                    recovered = true;
                    break;
                }

                lost += ((killed_ms != 0) && !answered) ? 1 : 0;
                Pause((killed_ms != 0) ? milliseconds(500) : PING_INTERVAL);
            }

            const DriverStatus driver = GetDriverStatus(DriverId::WIFI);
            NetworkStack::DhcpStatus after;

            //  The driver, link and lease are checked even when pings never came back, so a restart is judged apart
            //      from the frames.

            if (session.Check(recovered, "pings never came back after the driver was killed"))
            {
                session.context << minstd::format(session.buffer, "  driver {} killed mid-ping; driver {} answering {} ms later, {} ping(s) lost\n",
                                                  killed, driver.process_id, NowMs() - killed_ms, lost);
            }
            else
            {
                session.context << minstd::format(session.buffer, "  driver {} killed mid-ping; driver {} running, link {}\n", killed,
                                                  driver.process_id, LinkUp(session) ? "up" : "down");
            }

            session.Check((driver.process_id != 0) && (driver.process_id != killed), "the same driver is still running");
            session.Check(LinkUp(session), "the link isn't up");
            session.Check(Leased(after) && (after.lease.address == before.lease.address), "wlan0 didn't keep its lease");

            if (recovered)
            {
                CheckPings(session, peer, "ping after the restart");
            }
        }
    } // namespace wifi_test

    void CLITestWiFiCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        using namespace wifi_test;

        const char *name = nullptr;
        IPv4Address peer;

        //  An address is the host to ping, anything else the name to look up, in either order.

        for (const char *token = parser.NextToken(); token != nullptr; token = parser.NextToken())
        {
            IPv4Address address;

            if (IPv4Address::FromString(token, address) && peer.IsUnspecified() && !address.IsUnspecified())
            {
                peer = address;
            }
            else if (name == nullptr)
            {
                name = token;
            }
            else
            {
                context << "Usage: test wifi [PEER] [NAME]: PEER an address that answers pings, the gateway by default\n";
                return;
            }
        }

        context << "\ntest wifi: the joined network's link, DHCP, ping and DNS, then the driver killed mid-ping\n";

        RingNetworkInterface *interface = GetWiFiInterface();

        if (!WiFiPresent() || (interface == nullptr))
        {
            context << "test wifi: no WiFi chip here\n";
            return;
        }

        Session session(context, *interface);
        IPv4Address::ToStringBuffer address;
        IPv4Address::ToStringBuffer gateway;
        IPv4Address::ToStringBuffer dns;
        NetworkStack::DhcpStatus lease;

        name = (name != nullptr) ? name : DEFAULT_NAME;

        const WiFiLinkStatus wanted = GetWiFiLinkStatus();

        if (!wanted.wanted)
        {
            context << "FAIL: wifi test -- no network to join: put one in /wifi.txt, or `wifi join` one\n";
            return;
        }

        const int64_t link_ms = AwaitCondition([&]()
                                               { return LinkUp(session); },
                                               LINK_WAIT_MS);

        if (session.Check(link_ms >= 0, "the link didn't come up"))
        {
            context << minstd::format(session.buffer, "  link up on '{}' after {} ms\n", wanted.ssid, link_ms);

            const int64_t lease_ms = AwaitCondition([&]()
                                                    { return Leased(lease); },
                                                    LEASE_WAIT_MS);

            if (session.Check(lease_ms >= 0, "no DHCP lease"))
            {
                context << minstd::format(session.buffer, "  lease {}/{}, gateway {}, DNS {}, for {} s, after {} ms\n",
                                          lease.lease.address.ToString(address), lease.lease.prefix_length,
                                          lease.lease.gateway.ToString(gateway), lease.lease.dns_server.ToString(dns),
                                          lease.lease.lease_seconds, lease_ms);

                if (session.Check(!lease.lease.gateway.IsUnspecified(), "the lease names no gateway"))
                {
                    //  Some routers answer no pings at all, so another host can stand in for the gateway.

                    peer = peer.IsUnspecified() ? lease.lease.gateway : peer;

                    if (CheckPings(session, peer, (peer == lease.lease.gateway) ? "ping gateway" : "ping") == 0)
                    {
                        context << minstd::format(session.buffer, "  {} answered no pings: if it never does, give `test wifi` the "
                                                                  "address of a host that does\n",
                                                  peer.ToString(address));
                    }

                    const IPv4Address remote = CheckLookup(session, name);

                    if (!remote.IsUnspecified())
                    {
                        CheckPings(session, remote, "ping", false);
                    }

                    CheckDriverKilled(session, peer, lease);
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
