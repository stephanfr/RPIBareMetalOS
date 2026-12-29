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
        using minimaltcpip::dhcp_client;
        using minimaltcpip::dns_name;
        using minimaltcpip::ipv4_address;
        using minimaltcpip::network_stack;
        using minstd::chrono::milliseconds;
        using EchoState = network_stack::echo_state;
        using State = dhcp_client::client_state;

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
            return (GetWiFiLinkStatus().state == WIFI_LINK_UP) && session.nic.link_up();
        }

        //  STOPPED when wlan0 isn't configured by DHCP.

        network_stack::dhcp_status DhcpNow()
        {
            const DhcpStatusResult status = GetDhcpStatus(WIFI_INTERFACE_NAME);

            return status ? *status : network_stack::dhcp_status();
        }

        bool Leased(const network_stack::dhcp_status &status)
        {
            return (status.state_ == State::BOUND) || (status.state_ == State::RENEWING) || (status.state_ == State::REBINDING);
        }

        //  Without 'required' the result is only reported: a firewall may drop every ping past the LAN.

        uint32_t CheckPings(Session &session, ipv4_address destination, const char *label, bool required = true)
        {
            uint32_t replies = 0;
            uint64_t total_us = 0;
            minstd::string_view last_failure;

            for (uint32_t sequence = 1; sequence <= PINGS; sequence++)
            {
                const PingResult result = Ping(destination, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);

                if (result && (result->state_ == EchoState::REPLIED))
                {
                    replies++;
                    total_us += result->round_trip_us_;
                }
                else
                {
                    last_failure = ToString(result);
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
            const ResolveResult first = Resolve(minstd::string_view(name), RESOLVE_TIMEOUT);

            if (!session.Check(first && first->ipv4(), "the name didn't resolve"))
            {
                session.context << minstd::format(session.buffer, "  {}: {}\n", name, ToString(first));
                return ipv4_address();
            }

            const ipv4_address address = *first->ipv4();
            const ResolveResult again = Resolve(minstd::string_view(name), RESOLVE_TIMEOUT);

            session.context << minstd::format(session.buffer, "  {} is {} ({} quer{})\n", name, address.to_string(), first->queries_,
                                              (first->queries_ == 1) ? "y" : "ies");
            session.Check(again && again->cached_ && (again->ipv4() == address), "the second lookup didn't come from the cache");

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

        void CheckDriverReplaced(Session &session, ipv4_address peer, bool peer_answers, const network_stack::dhcp_status &before, Replacement how)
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
                                                 { return !session.nic.link_up(); },
                                                 LINK_DOWN_WAIT_MS) >= 0,
                                  "wlan0's link stayed up after the driver was replaced");
                }

                if (!peer_answers)
                {
                    if ((killed_ms != 0) && (GetDriverStatus(DriverId::WIFI).process_id != killed) && LinkUp(session) && Leased(DhcpNow()))
                    {
                        recovered = true;
                        break;
                    }

                    Pause(PING_INTERVAL);
                    continue;
                }

                const PingResult result = Ping(peer, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);
                const bool answered = result && (result->state_ == EchoState::REPLIED);

                if ((killed_ms != 0) && answered)
                {
                    recovered = true;
                    break;
                }

                lost += ((killed_ms != 0) && !answered) ? 1 : 0;
                Pause((killed_ms != 0) ? milliseconds(500) : PING_INTERVAL);
            }

            const DriverStatus driver = GetDriverStatus(DriverId::WIFI);
            const network_stack::dhcp_status after = DhcpNow();

            //  The driver, link and lease are checked even when pings never came back, so a restart is judged apart
            //      from the frames.

            if (!session.Check(recovered, peer_answers ? "pings never came back after the driver was replaced"
                                                       : "the link and the lease never came back after the driver was replaced"))
            {
                session.context << minstd::format(session.buffer, "  driver {} {} mid-ping; driver {} running, link {}\n", killed, replaced,
                                                  driver.process_id, LinkUp(session) ? "up" : "down");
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
            session.Check(LinkUp(session), "the link isn't up");
            session.Check(Leased(after) && (after.lease_.ip_address_ == before.lease_.ip_address_), "wlan0 didn't keep its lease");

            if (recovered && peer_answers)
            {
                CheckPings(session, peer, "ping after the restart");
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

        context << "\ntest wifi: the joined network's link, DHCP, ping and DNS, then the driver swapped and killed mid-ping\n";

        const RingNetworkInterfaceResult interface = GetWiFiInterface();

        if (!WiFiPresent() || !interface)
        {
            context << "test wifi: no WiFi chip here\n";
            return;
        }

        Session session(context, *interface);
        network_stack::dhcp_status lease;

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
                                                    {
                                                        lease = DhcpNow();
                                                        return Leased(lease); },
                                                    LEASE_WAIT_MS);

            if (session.Check(lease_ms >= 0, "no DHCP lease"))
            {
                context << minstd::format(session.buffer, "  lease {}/{}, gateway {}, DNS {}, for {} s, after {} ms\n",
                                          lease.lease_.ip_address_.to_string(), lease.lease_.prefix_length_,
                                          lease.lease_.gateway_ip_address_.to_string(), lease.lease_.dns_server_ip_address_.to_string(),
                                          lease.lease_.lease_seconds_, lease_ms);

                if (session.Check(!lease.lease_.gateway_ip_address_.is_unspecified(), "the lease names no gateway"))
                {
                    //  Some routers answer no pings at all, so another host can stand in for the gateway.

                    peer = peer.is_unspecified() ? lease.lease_.gateway_ip_address_ : peer;

                    const bool peer_answers = (CheckPings(session, peer, (peer == lease.lease_.gateway_ip_address_) ? "ping gateway" : "ping") != 0);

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
                    }

                    CheckDriverReplaced(session, peer, peer_answers, lease, Replacement::SWAP);
                    CheckDriverReplaced(session, peer, peer_answers, lease, Replacement::KILL);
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
