// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "commands.h"

#include <bytes>
#include <chrono>
#include <format>
#include <string_view>

#include <minimaltcpip.h>

#include "cli/command_parser.h"
#include "heaps.h"
#include "inspect.h"
#include "net/address_conversion.h"
#include "net/network_calls.h"
#include "program_control.h"
#include "test_support.h"

namespace
{
    using minimaltcpip::dns_name;
    using minimaltcpip::ipv4_address;
    using minstd::chrono::milliseconds;

    constexpr minstd::string_view WIFI_INTERFACE_NAME = "wlan0";

    //  A real network loses the odd frame, so a ping check asks for most of its echoes, not all.

    constexpr uint32_t PINGS = 5;
    constexpr uint32_t PINGS_NEEDED = 3;
    constexpr size_t PING_PAYLOAD = 56;
    constexpr milliseconds PING_TIMEOUT(2000);
    constexpr milliseconds PING_INTERVAL(200);
    constexpr milliseconds POLL_INTERVAL(100);
    constexpr milliseconds RESOLVE_TIMEOUT(8000);
    constexpr milliseconds WEB_TIMEOUT(10000);
    constexpr milliseconds LINK_WAIT(90000);            //  a driver's start, the firmware's load, a scan and a join
    constexpr milliseconds LEASE_WAIT(30000);
    constexpr milliseconds LINK_DOWN_WAIT(10000);
    constexpr uint64_t RECOVERY_WAIT_US = 120000000;
    constexpr uint32_t KILL_AFTER_PINGS = 3;

    //  Answers ping, and its name resolves wherever DNS works.

    constexpr minstd::string_view DEFAULT_NAME = "one.one.one.one";

    //  The time until 'done' held, or -1 if 'timeout' passed first.

    template <typename Done>
    int64_t TimeUntil(Done &&done, milliseconds timeout)
    {
        const uint64_t start = NowUs();

        return Await(done, timeout, POLL_INTERVAL) ? static_cast<int64_t>((NowUs() - start) / 1000) : -1;
    }

    //  As the network service has it.

    bool LinkUp()
    {
        const NetworkValue<NetworkInterface> nic = GetNetworkInterface(WIFI_INTERFACE_NAME);

        return nic && (nic->link_up != 0);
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

    uint32_t CheckPings(TestRun &run, ipv4_address destination, minstd::string_view label, bool required = true)
    {
        line_buffer line;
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

            PauseFor(PING_INTERVAL);
        }

        run << minstd::format(line, "  {} {}: {} of {} answered", label, destination.to_string(), replies, PINGS);

        if (replies > 0)
        {
            run << minstd::format(line, ", {} ms on average", total_us / replies / 1000);
        }

        //  Whether the next hop never resolved or the echo went unanswered, which the count alone can't say.

        if (replies < PINGS)
        {
            run << minstd::format(line, "; the last unanswered one {}", last_failure);
        }

        run << "\n";
        if (required)
        {
            run.Check(replies >= PINGS_NEEDED, "too few pings answered");
        }
        else if (replies == 0)
        {
            run << "  (not a failure: a firewall may drop pings to the internet)\n";
        }

        return replies;
    }

    ipv4_address CheckLookup(TestRun &run, minstd::string_view name)
    {
        line_buffer line;
        const LookupOutcome first = Resolve(name, RESOLVE_TIMEOUT);

        if (!run.Check(first.ipv4().has_value(), "the name didn't resolve"))
        {
            run << minstd::format(line, "  {}: {}\n", name, ToString(first.result_));
            return ipv4_address();
        }

        const ipv4_address address = *first.ipv4();
        const LookupOutcome again = Resolve(name, RESOLVE_TIMEOUT);

        run << minstd::format(line, "  {} is {} ({} quer{})\n", name, address.to_string(), first.queries_,
                              minstd::string_view((first.queries_ == 1) ? "y" : "ies"));
        run.Check((again.queries_ == 0) && (again.ipv4() == address), "the second lookup didn't come from the cache");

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

    void CheckDriverReplaced(TestRun &run, ipv4_address peer, bool peer_answers, const NetworkDhcp &before, Replacement how)
    {
        line_buffer line;
        const minstd::string_view replaced((how == Replacement::SWAP) ? "swapped" : "killed");
        const uint32_t swaps = ProgramNow("wifi").swaps_;
        const uint32_t killed = ProgramNow("wifi").process_id_;
        const uint64_t start = NowUs();
        uint64_t replaced_us = 0;
        uint32_t lost = 0;
        bool recovered = false;

        for (uint32_t sequence = 1; NowUs() - start < RECOVERY_WAIT_US; sequence++)
        {
            if (sequence == KILL_AFTER_PINGS + 1)
            {
                if (how == Replacement::SWAP)
                {
                    run.Check(RequestSwap("wifi"), "the swap was refused");
                }
                else
                {
                    run.Check(RestartProgram("wifi"), "the driver couldn't be killed");
                }

                replaced_us = NowUs();

                run.Check(TimeUntil([&]()
                                    { return !LinkUp(); },
                                    LINK_DOWN_WAIT) >= 0,
                          "wlan0's link stayed up after the driver was replaced");
            }

            if (!peer_answers)
            {
                if ((replaced_us != 0) && (ProgramNow("wifi").process_id_ != killed) && LinkUp() && Leased(DhcpNow()))
                {
                    recovered = true;
                    break;
                }

                PauseFor(PING_INTERVAL);
                continue;
            }

            const PingOutcome result = Ping(peer, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);
            const bool answered = result.result_ == NetworkResult::SUCCESS;

            if ((replaced_us != 0) && answered)
            {
                recovered = true;
                break;
            }

            lost += ((replaced_us != 0) && !answered) ? 1 : 0;
            PauseFor((replaced_us != 0) ? milliseconds(500) : PING_INTERVAL);
        }

        const ProgramInformation driver = ProgramNow("wifi");
        const NetworkDhcp after = DhcpNow();

        //  The driver, link and lease are checked even when pings never came back, so a restart is judged apart
        //      from the frames.

        if (!run.Check(recovered, minstd::string_view(peer_answers ? "pings never came back after the driver was replaced"
                                                                   : "the link and the lease never came back after the driver was replaced")))
        {
            run << minstd::format(line, "  driver {} {} mid-ping; driver {} running, link {}\n", killed, replaced,
                                  driver.process_id_, minstd::string_view(LinkUp() ? "up" : "down"));
        }
        else if (peer_answers)
        {
            run << minstd::format(line, "  driver {} {} mid-ping; driver {} answering {} ms later, {} ping(s) lost\n",
                                  killed, replaced, driver.process_id_, (NowUs() - replaced_us) / 1000, lost);
        }
        else
        {
            run << minstd::format(line, "  driver {} {}; driver {} has the link up {} ms later, and no pings to go by\n",
                                  killed, replaced, driver.process_id_, (NowUs() - replaced_us) / 1000);
        }

        run.Check((driver.process_id_ != 0) && (driver.process_id_ != killed), "the same driver is still running");
        run.Check(driver.swaps_ == swaps + ((how == Replacement::SWAP) ? 1 : 0), "the driver wasn't swapped, or was when killed");
        run.Check(LinkUp(), "the link isn't up");
        run.Check(Leased(after) && (Ipv4From(after.address) == Ipv4From(before.address)), "wlan0 didn't keep its lease");

        if (recovered && peer_answers)
        {
            CheckPings(run, peer, "ping after the restart");
        }
    }

    //  The WiFi driver keeps the network joined for the next service.  A swapped one passes its lease on, and the kernel tells the
    //      successor of a killed one to ask for another.

    void CheckServiceReplaced(TestRun &run, ipv4_address peer, bool peer_answers, Replacement how)
    {
        line_buffer line;
        const minstd::string_view replaced((how == Replacement::SWAP) ? "swapped" : "killed");
        const ProgramInformation before = ProgramNow("network");
        const uint32_t driver = ProgramNow("wifi").process_id_;
        const int64_t acquired = DhcpNow().acquired;

        if (how == Replacement::SWAP)
        {
            run.Check(RequestSwap("network"), "the service's swap was refused");
        }
        else
        {
            run.Check(RestartProgram("network"), "the service couldn't be killed");
        }

        const int64_t lease_ms = TimeUntil([&]()
                                           {
                                                    const ProgramInformation now = ProgramNow("network");

                                                    return (now.process_id_ != before.process_id_) && ((how == Replacement::KILL) || (now.swaps_ != before.swaps_)) &&
                                                           LinkUp() && Leased(DhcpNow()); },
                                           LEASE_WAIT);

        if (run.Check(lease_ms >= 0, "no lease under a new network service"))
        {
            run << minstd::format(line, "  network service {} {}: {} leased under a new one {} ms later\n", before.process_id_, replaced,
                                  Ipv4From(DhcpNow().address).to_string(), lease_ms);
        }

        run.Check((how == Replacement::KILL) || (DhcpNow().acquired == acquired), "the swapped service didn't keep its lease");
        run.Check(ProgramNow("network").swaps_ == before.swaps_ + ((how == Replacement::SWAP) ? 1 : 0), "the service wasn't swapped, or was when killed");
        run.Check(ProgramNow("wifi").process_id_ == driver, "the WiFi driver was restarted with the service");

        if (peer_answers)
        {
            CheckPings(run, peer, "ping from the new service");
        }
    }

    //  A web server's answer to the name, which a firewall may prevent.

    void ShowWebServer(TestRun &run, minstd::string_view name)
    {
        line_buffer line;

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
            run << minstd::format(line, "  {} port 80: {} bytes back\n", name, (*reply)->length());
        }
        else
        {
            run << minstd::format(line, "  {} port 80: {} (not a failure: a firewall may prevent it)\n", name, ToString(reply.result_code()));
        }
    }
} // namespace

void TestWiFi(cli::CommandParser &parser, Session &session)
{
    line_buffer line;
    TestRun run(session);
    minstd::string_view name;
    ipv4_address peer;

    //  An address is the host to ping, anything else the name to look up, in either order.

    for (const char *token = parser.NextToken(); token != nullptr; token = parser.NextToken())
    {
        const ipv4_address::parse_result address = ipv4_address::from_string(minstd::string_view(token));

        if (address && peer.is_unspecified() && !address->is_unspecified())
        {
            peer = *address;
        }
        else if (name.empty() && dns_name::parse(minstd::string_view(token)))
        {
            name = minstd::string_view(token);
        }
        else
        {
            run << minstd::format(line, "'{}' is not an address, or a name to look up\n", minstd::string_view(token));
            run << "Usage: test wifi [PEER] [NAME]: PEER an address that answers pings, the gateway by default\n";
            return;
        }
    }

    run << "\ntest wifi: the joined network's link, DHCP, ping and DNS, then the driver, swapped and killed mid-ping, and the network service, likewise\n";

    const auto wifi = InspectOne<WiFiInformation>(INSPECT_WIFI);

    if (!wifi)
    {
        run << "test wifi: no WiFi chip here\n";
        return;
    }

    NetworkDhcp lease = {};

    name = name.empty() ? DEFAULT_NAME : name;

    if (wifi->wanted_ == 0)
    {
        run << "FAIL: wifi test -- no network to join: put one in /wifi.txt, or `wifi join` one\n";
        return;
    }

    const int64_t link_ms = TimeUntil([&]()
                                      { return LinkUp(); },
                                      LINK_WAIT);

    if (run.Check(link_ms >= 0, "the link didn't come up"))
    {
        run << minstd::format(line, "  link up on '{}' after {} ms\n", TextOf(wifi->wanted_ssid_), link_ms);

        const int64_t lease_ms = TimeUntil([&]()
                                           {
                                                    lease = DhcpNow();
                                                    return Leased(lease); },
                                           LEASE_WAIT);

        if (run.Check(lease_ms >= 0, "no DHCP lease"))
        {
            const ipv4_address gateway = Ipv4From(lease.gateway);

            run << minstd::format(line, "  lease {}/{}, gateway {}, DNS {}, for {} s, after {} ms\n",
                                  Ipv4From(lease.address).to_string(), lease.prefix_length, gateway.to_string(), Ipv4From(lease.dns_server).to_string(),
                                  lease.lease_seconds, lease_ms);

            if (run.Check(!gateway.is_unspecified(), "the lease names no gateway"))
            {
                //  Some routers answer no pings at all, so another host can stand in for the gateway.

                peer = peer.is_unspecified() ? gateway : peer;

                const bool peer_answers = (CheckPings(run, peer, minstd::string_view((peer == gateway) ? "ping gateway" : "ping")) != 0);

                if (!peer_answers)
                {
                    run << minstd::format(line, "  {} answered no pings: if it never does, give `test wifi` the "
                                                "address of a host that does\n",
                                          peer.to_string());
                }

                const ipv4_address remote = CheckLookup(run, name);

                if (!remote.is_unspecified())
                {
                    CheckPings(run, remote, "ping", false);
                    ShowWebServer(run, name);
                }

                CheckDriverReplaced(run, peer, peer_answers, lease, Replacement::SWAP);
                CheckDriverReplaced(run, peer, peer_answers, lease, Replacement::KILL);
                CheckServiceReplaced(run, peer, peer_answers, Replacement::SWAP);
                CheckServiceReplaced(run, peer, peer_answers, Replacement::KILL);
            }
        }
    }

    run.End("wifi test");
}
