// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "commands.h"

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <bytes>
#include <chrono>
#include <format>
#include <string_view>

#include <minimaltcpip.h>

#include "channel_handle.h"
#include "heaps.h"
#include "inspect.h"
#include "net/network_calls.h"
#include "net/network_client.h"
#include "network_settings.h"
#include "packet_ring.h"
#include "program_control.h"
#include "system_calls.h"
#include "test_nic_client.h"
#include "test_support.h"

namespace
{
    using minstd::byte_region;
    using minstd::byte_view;
    using minstd::chrono::milliseconds;

    constexpr milliseconds POLL(10);
    constexpr milliseconds TIMEOUT(10000);
    constexpr milliseconds LEASE_TIMEOUT(30000);
    constexpr uint64_t BLAST_MS = 1000;
    constexpr size_t STREAM_BYTES = 65536;
    constexpr size_t BLAST_PAYLOAD = 1472;
    constexpr uint32_t UDP_ECHOES = 20;
    constexpr uint32_t PINGS = 5;
    constexpr uint32_t PING_BYTES = 56;
    constexpr uint32_t CLOSED_PORT = 81;
    constexpr uint32_t PREFIX = 24;

    constexpr minstd::string_view INTERFACE_NAME = "tnic0";

    ChannelHandle channel_handle(CHANNEL_NAME_NETWORK);

    using Buffer = minstd::array<uint8_t, NETWORK_DATA_SIZE>;

    void PutAddress(uint32_t address, uint8_t (&bytes)[16])
    {
        for (uint32_t i = 0; i < 4; i++)
        {
            bytes[i] = static_cast<uint8_t>(address >> (24 - 8 * i));
        }
    }

    void PutHalf(uint64_t half, uint8_t *bytes)
    {
        for (uint32_t i = 0; i < 8; i++)
        {
            bytes[i] = static_cast<uint8_t>(half >> (56 - 8 * i));
        }
    }

    NetworkAddress Ipv4(uint32_t address, uint32_t port = 0)
    {
        NetworkAddress result = {.family = NETWORK_IPV4, .port = port, .bytes = {}};

        PutAddress(address, result.bytes);

        return result;
    }

    NetworkAddress PeerIpv6(uint32_t port = 0)
    {
        NetworkAddress result = {.family = NETWORK_IPV6, .port = port, .bytes = {}};

        PutHalf(TEST_NIC_IPV6_PREFIX, result.bytes);
        PutHalf(TEST_NIC_IPV6_PEER, result.bytes + 8);

        return result;
    }

    //  A run, with the data its checks send and receive.

    class ServiceRun : public TestRun
    {
    public:
        ServiceRun(Session &session, Buffer &sent, Buffer &received)
            : TestRun(session),
              sent_(sent),
              received_(received)
        {
        }

        byte_view Sent() const
        {
            return byte_view(sent_);
        }

        byte_view Received() const
        {
            return byte_view(received_);
        }

        byte_region Receive()
        {
            return byte_region(received_);
        }

        //  Whether the answer is 'expected', after saying what it is if it isn't.

        bool Gives(const NetworkAnswer &answer, int32_t expected, minstd::string_view what)
        {
            if (!answer.Gave(expected))
            {
                line_buffer line;

                Fail(minstd::format(line, "{}: channel {}, result {}", what, answer.channel_, answer.reply_.result));
            }

            return answer.Gave(expected);
        }

    private:
        Buffer &sent_;
        Buffer &received_;
    };

    NetworkAnswer Settle(uint64_t handle, byte_region received = {})
    {
        return AwaitNetwork({.operation = NETWORK_STATE, .handle = handle}, TIMEOUT, {}, received);
    }

    NetworkAnswer Close(uint64_t handle)
    {
        return AskNetwork({.operation = NETWORK_CLOSE, .handle = handle});
    }

    int TestNicCall(uint32_t kind, uint32_t count, TestNicReply &reply)
    {
        const TestNicRequest request = {.kind = kind, .count = count, .length = 0, .address = 0, .address6 = {}};

        return AskTestNic(request, reply);
    }

    bool Describe(NetworkInterface &interface)
    {
        const NetworkValue<NetworkInterface> now = GetNetworkInterface(INTERFACE_NAME);

        interface = now.value_or(NetworkInterface{});

        return static_cast<bool>(now);
    }

    template <typename Condition>
    bool AwaitInterface(NetworkInterface &interface, Condition &&condition)
    {
        return Await([&]() { return Describe(interface) && condition(); });
    }

    bool Configure(ServiceRun &run, const NetworkConfiguration &configuration, minstd::string_view what)
    {
        return run.Check(ConfigureNetworkInterface(INTERFACE_NAME, configuration) == NetworkResult::SUCCESS, what);
    }

    bool UseStaticAddress(ServiceRun &run)
    {
        NetworkConfiguration configuration = {.family = NETWORK_IPV4, .mode = NETWORK_STATIC, .prefix_length = PREFIX, .address = {}, .gateway = {}, .dns_server = {}};
        NetworkInterface interface = {};

        PutAddress(TEST_NIC_LEASE_ADDRESS, configuration.address);
        PutAddress(TEST_NIC_PEER_ADDRESS, configuration.gateway);
        PutAddress(TEST_NIC_PEER_ADDRESS, configuration.dns_server);

        return Configure(run, configuration, "the static address could not be set") &&
               run.Check(AwaitInterface(interface, [&]() { return interface.ipv4.state == NETWORK_ADDRESS_IN_USE; }), "the static address never came into use");
    }

    //  Its time in microseconds, or -1.

    int64_t Ping(const NetworkAddress &address, uint32_t sequence, uint32_t timeout_ms = 2000, uint32_t interface = 0)
    {
        const uint64_t start = NowUs();
        const NetworkAnswer opened =
            AskNetwork({.operation = NETWORK_PING, .interface = interface, .address = address, .length = PING_BYTES, .timeout_ms = timeout_ms, .sequence = sequence});

        if (!opened.Gave(NETWORK_SUCCESS))
        {
            return -1;
        }

        const bool answered = Settle(opened.reply_.handle).Gave(NETWORK_SUCCESS);
        const int64_t elapsed = static_cast<int64_t>(NowUs() - start);

        (void)Close(opened.reply_.handle);

        return answered ? elapsed : -1;
    }

    //  Frames sent before the service attaches to a new NIC driver are lost.

    bool AwaitPing(const NetworkAddress &address = Ipv4(TEST_NIC_PEER_ADDRESS), uint32_t interface = 0, uint64_t limit_us = 10000000)
    {
        const uint64_t start = NowUs();

        while (NowUs() - start < limit_us)
        {
            if (Ping(address, 0, 200, interface) >= 0)
            {
                return true;
            }

            PauseFor(POLL);
        }

        return false;
    }

    bool CheckPings(ServiceRun &run, const NetworkAddress &address, minstd::string_view what)
    {
        line_buffer line;
        uint32_t answered = 0;
        int64_t least = INT64_MAX;

        for (uint32_t i = 0; i < PINGS; i++)
        {
            const int64_t time = Ping(address, i);

            answered += (time >= 0) ? 1 : 0;
            least = (time >= 0) ? minstd::min(least, time) : least;
        }

        if (!run.Check(answered == PINGS, what))
        {
            return false;
        }

        run << minstd::format(line, "  {}: {} of {} replied, {} us at best\n", what, answered, PINGS, least);

        return true;
    }

    //  A connection that is open, or 0.

    uint64_t Connect(ServiceRun &run, const NetworkAddress &address)
    {
        const NetworkAnswer opened = AskNetwork({.operation = NETWORK_CONNECT, .address = address});

        if (!run.Gives(opened, NETWORK_SUCCESS, "a connect") ||
            !run.Gives(Settle(opened.reply_.handle), NETWORK_SUCCESS, "a connection being made"))
        {
            return 0;
        }

        return opened.reply_.handle;
    }

    void CheckUdp(ServiceRun &run)
    {
        line_buffer line;
        const NetworkAnswer opened = AskNetwork({.operation = NETWORK_OPEN_UDP});
        uint32_t intact = 0;

        if (!run.Gives(opened, NETWORK_SUCCESS, "opening a UDP socket"))
        {
            return;
        }

        const uint64_t socket = opened.reply_.handle;

        for (uint32_t i = 0; i < UDP_ECHOES; i++)
        {
            const byte_view datagram = run.Sent().subview(i).first(1 + (i * 77) % 1400);
            const NetworkAnswer sent =
                AskNetwork({.operation = NETWORK_SEND, .handle = socket, .address = Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_ECHO_PORT)}, datagram);
            const NetworkAnswer echo =
                AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = socket, .length = NETWORK_DATA_SIZE}, TIMEOUT, {}, run.Receive());

            intact += (sent.Gave(NETWORK_SUCCESS) && echo.Gave(NETWORK_SUCCESS) && (echo.reply_.address.port == TEST_NIC_ECHO_PORT) &&
                       equal_bytes(run.Received().first(echo.reply_.length), datagram))
                          ? 1
                          : 0;
        }

        if (run.Check(intact == UDP_ECHOES, "UDP echoes were lost or altered"))
        {
            run << minstd::format(line, "  udp echo: {} datagrams back intact\n", intact);
        }

        const NetworkRequest datagram = {.operation = NETWORK_SEND, .handle = socket, .address = Ipv4(TEST_NIC_PEER_ADDRESS, CLOSED_PORT)};
        const uint64_t start = NowUs();
        uint32_t count = 0;
        uint32_t full = 0;
        uint64_t last_sent = start;
        uint64_t longest_full = 0;
        bool ok = true;

        while (ok && (NowUs() - start < BLAST_MS * 1000))
        {
            const NetworkAnswer sent = AskNetwork(datagram, run.Sent().first(BLAST_PAYLOAD));

            ok = sent.Gave(NETWORK_SUCCESS) || sent.Gave(NETWORK_NOT_SENT);

            if (sent.Gave(NETWORK_SUCCESS))
            {
                count++;
                last_sent = NowUs();
            }
            else
            {
                full++;
                longest_full = minstd::max(longest_full, NowUs() - last_sent);
            }
        }

        if (run.Check(ok && (count > 0), "the UDP blast failed"))
        {
            run << minstd::format(line, "  udp blast: {} datagrams in {} ms, the ring full {} time(s), for {} us at most\n", count, (NowUs() - start) / 1000,
                                  full, longest_full);
        }

        run.Gives(Close(socket), NETWORK_SUCCESS, "closing a UDP socket");
    }

    void CheckStream(ServiceRun &run, const NetworkAddress &address, minstd::string_view label)
    {
        line_buffer line;
        const uint64_t connection = Connect(run, address);

        if (connection == 0)
        {
            return;
        }

        const uint64_t start = NowUs();
        size_t sent = 0;
        size_t received = 0;
        bool intact = true;
        NetworkAnswer read;

        //  The peer stops reading while it has echoes to send, so both are kept going.

        while (intact && !read.Gave(NETWORK_ENDED) && (NowUs() - start < 10000000))
        {
            if (sent < STREAM_BYTES)
            {
                const NetworkAnswer queued = AskNetwork({.operation = NETWORK_SEND, .handle = connection}, run.Sent().subview(sent));

                sent += queued.reply_.size;
                intact = queued.Gave(NETWORK_SUCCESS) || queued.Gave(NETWORK_WOULD_BLOCK);

                if (sent == STREAM_BYTES)
                {
                    run.Gives(AskNetwork({.operation = NETWORK_SHUTDOWN, .handle = connection}), NETWORK_SUCCESS, "a shutdown");
                }
            }

            read = AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = connection, .length = NETWORK_DATA_SIZE}, milliseconds((sent < STREAM_BYTES) ? 10 : 1000),
                                {}, run.Receive());

            if (read.Gave(NETWORK_SUCCESS))
            {
                intact = intact && equal_bytes(run.Received().first(read.reply_.length), run.Sent().subview(received).first(read.reply_.length));
                received += read.reply_.length;
            }
            else
            {
                intact = intact && (read.Gave(NETWORK_WOULD_BLOCK) || read.Gave(NETWORK_ENDED));
            }
        }

        const uint64_t elapsed = NowUs() - start;

        if (run.Check(intact, "a stream's echo failed, or wasn't what was sent") &&
            run.Check(received == STREAM_BYTES, "a stream's echo stopped short") &&
            run.Check(Await([&]() { return AskNetwork({.operation = NETWORK_STATE, .handle = connection}).Gave(NETWORK_ENDED); }), "a stream didn't end"))
        {
            run << minstd::format(line, "  {}: {} bytes echoed, in order, in {} ms\n", label, received, elapsed / 1000);
        }

        run.Gives(Close(connection), NETWORK_SUCCESS, "closing a connection");
    }

    void CheckTcpBlast(ServiceRun &run)
    {
        line_buffer line;
        TestNicReply before = {};
        TestNicReply after = {};

        run.Check(TestNicCall(TEST_NIC_REQUEST_COUNTERS, 0, before) == CHANNEL_SUCCESS, "the test NIC gave no counters");

        const uint64_t connection = Connect(run, Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_TCP_DISCARD_PORT));

        if (connection == 0)
        {
            return;
        }

        const uint64_t start = NowUs();
        uint64_t bytes = 0;
        bool ok = true;

        while (ok && (NowUs() - start < BLAST_MS * 1000))
        {
            const NetworkAnswer sent = AwaitNetwork({.operation = NETWORK_SEND, .handle = connection}, TIMEOUT, run.Sent());

            ok = sent.Gave(NETWORK_SUCCESS);
            bytes += sent.reply_.size;
        }

        run.Check(ok, "the TCP blast failed");
        run.Gives(AskNetwork({.operation = NETWORK_SHUTDOWN, .handle = connection}), NETWORK_SUCCESS, "a shutdown");
        run.Check(Await([&]() { return AskNetwork({.operation = NETWORK_STATE, .handle = connection}).Gave(NETWORK_ENDED); }), "the blast's connection didn't end");

        const uint64_t elapsed = NowUs() - start;

        run.Gives(Close(connection), NETWORK_SUCCESS, "closing a connection");
        run.Check(TestNicCall(TEST_NIC_REQUEST_COUNTERS, 0, after) == CHANNEL_SUCCESS, "the test NIC gave no counters");

        if (run.Check(after.tcp_bytes_received - before.tcp_bytes_received == static_cast<uint32_t>(bytes), "the peer didn't get what the blast sent"))
        {
            run << minstd::format(line, "  tcp blast: {} bytes in {} ms, all acknowledged\n", bytes, elapsed / 1000);
        }
    }

    void CheckRefusals(ServiceRun &run)
    {
        const NetworkAnswer opened = AskNetwork({.operation = NETWORK_CONNECT, .address = Ipv4(TEST_NIC_PEER_ADDRESS, CLOSED_PORT)});

        run.Gives(opened, NETWORK_SUCCESS, "a connect to a closed port");
        run.Gives(Settle(opened.reply_.handle), NETWORK_REFUSED, "a closed port");
        run.Gives(Close(opened.reply_.handle), NETWORK_SUCCESS, "closing a refused connection");
        run.Gives(Close(opened.reply_.handle), NETWORK_BAD_HANDLE, "closing it again");

        const uint32_t short_request = 0;
        NetworkReply reply = {};
        ChannelClientCall call = {.request = &short_request,
                                  .request_length = sizeof(short_request),
                                  .reply = &reply,
                                  .reply_capacity = sizeof(reply),
                                  .timeout_microseconds = 2000000};
        const minstd::optional<uint32_t> channel = channel_handle.Connect();

        run.Check(channel && (sc_ChannelCall(*channel, &call) == CHANNEL_SUCCESS) && (reply.result == NETWORK_BAD_REQUEST), "a request too short was not refused");

        //  These are the kernel's to ask for.

        const NetworkConfiguration off = {.family = NETWORK_IPV4, .mode = NETWORK_OFF};
        const uint32_t interface = NetworkInterfaceNumber(INTERFACE_NAME).value_or(0);

        run.Gives(AskNetwork({.operation = NETWORK_CONFIGURE, .interface = interface}, byte_view(reinterpret_cast<const uint8_t *>(&off), sizeof(off))),
                  NETWORK_NOT_PERMITTED, "a program's own request to configure an interface");
        run.Gives(AskNetwork({.operation = NETWORK_TRACE, .interface = interface}), NETWORK_NOT_PERMITTED, "a program's own request for a trace");
        run << "  a closed port refused the connection; bad requests refused\n";
    }

    void CheckLookup(ServiceRun &run)
    {
        NetworkRequest request = {.operation = NETWORK_LOOKUP, .name_length = sizeof(TEST_NIC_DNS_NAME) - 1, .name = TEST_NIC_DNS_NAME};
        NetworkAnswer opened = AskNetwork(request);
        const NetworkAddress expected = Ipv4(TEST_NIC_PEER_ADDRESS);

        const bool found = run.Gives(Settle(opened.reply_.handle, run.Receive()), NETWORK_SUCCESS, "a lookup") &&
                           run.Check(memcmp(run.Received().data(), &expected, sizeof(expected)) == 0, "a lookup gave the wrong address");

        run.Gives(Close(opened.reply_.handle), NETWORK_SUCCESS, "closing a lookup");

        request.name[0] = 'x';
        opened = AskNetwork(request);

        if (run.Gives(Settle(opened.reply_.handle), NETWORK_NOT_FOUND, "a name that doesn't exist") && found)
        {
            run << "  lookup: " TEST_NIC_DNS_NAME " is 10.0.2.2, another name isn't there\n";
        }

        run.Gives(Close(opened.reply_.handle), NETWORK_SUCCESS, "closing a lookup");
    }

    //  The service swapped again and again under a stream that the peer echoes.  At the first swap both of the connection's buffers
    //      are full.  No call may fail, and every byte comes back in order.

    void CheckStreamThroughSwaps(ServiceRun &run, uint32_t swaps)
    {
        constexpr size_t BYTES_BETWEEN_SWAPS = 256 * 1024;
        constexpr uint32_t FULL_POLLS = 20;
        constexpr uint64_t LIMIT_US = 60000000;

        line_buffer line;
        const uint64_t connection = Connect(run, Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_TCP_ECHO_PORT));

        if (connection == 0)
        {
            return;
        }

        const ProgramInformation first = ProgramNow("network");
        const uint64_t start = NowUs();
        ProgramInformation before = first;
        uint32_t asked = 0;
        size_t next_swap = 0;           //  once so much has come back
        bool all_sent = false;
        size_t sent = 0;
        size_t received = 0;
        uint32_t full = 0;
        uint64_t longest = 0;
        bool ok = true;
        NetworkAnswer read;

        const auto ask = [&](const NetworkRequest &request, byte_view data)
        {
            const uint64_t asked_at = NowUs();
            const NetworkAnswer answer = AskNetwork(request, data, run.Receive());

            longest = minstd::max(longest, NowUs() - asked_at);
            ok = ok && (answer.Gave(NETWORK_WOULD_BLOCK) || answer.Gave(NETWORK_ENDED) || run.Gives(answer, NETWORK_SUCCESS, "a call as the service was swapped"));

            return answer;
        };

        while (ok && !read.Gave(NETWORK_ENDED) && (NowUs() - start < LIMIT_US))
        {
            if (!all_sent)
            {
                const NetworkAnswer queued = ask({.operation = NETWORK_SEND, .handle = connection}, run.Sent().subview(sent % NETWORK_DATA_SIZE));

                sent += queued.Gave(NETWORK_SUCCESS) ? queued.reply_.size : 0;
                full = (queued.Gave(NETWORK_WOULD_BLOCK) && (full < FULL_POLLS)) ? full + 1 : full;
            }

            if (full < FULL_POLLS)
            {
                PauseFor((full > 0) ? POLL : milliseconds(0));
                continue;               //  nothing is read until the peer stops reading, too
            }

            if ((asked > 0) && !SwapEnded(before, ProgramNow("network")))
            {
                next_swap = received + BYTES_BETWEEN_SWAPS;
            }
            else if ((received >= next_swap) && (asked < swaps))
            {
                before = ProgramNow("network");
                asked += RequestSwap("network") ? 1 : 0;
            }
            else if ((received >= next_swap) && !all_sent)
            {
                all_sent = true;
                (void)ask({.operation = NETWORK_SHUTDOWN, .handle = connection}, {});
            }

            read = ask({.operation = NETWORK_RECEIVE, .handle = connection, .length = static_cast<uint32_t>(NETWORK_DATA_SIZE - (received % NETWORK_DATA_SIZE))}, {});

            if (read.Gave(NETWORK_SUCCESS))
            {
                ok = run.Check(equal_bytes(run.Received().first(read.reply_.length),
                                           run.Sent().subview(received % NETWORK_DATA_SIZE).first(read.reply_.length)),
                               "a stream's echo wasn't what was sent as the service was swapped");
                received += read.reply_.length;
            }
            else if (read.Gave(NETWORK_WOULD_BLOCK))
            {
                PauseFor(milliseconds(1));
            }
        }

        const uint64_t elapsed = NowUs() - start;

        run.Check(Await([&]() { return SwapEnded(before, ProgramNow("network")); }, SWAP_LIMIT), "a swap did not end");

        const ProgramInformation after = ProgramNow("network");

        if (ok && run.Check(all_sent && (received == sent), "a stream's echo stopped short as the service was swapped") &&
            run.Check((after.swaps_ == first.swaps_ + swaps) && (after.failed_swaps_ == first.failed_swaps_), "not every swap succeeded"))
        {
            run << minstd::format(line, "  the service swapped {} times under a stream: {} bytes echoed, in order, in {} ms, and the longest call took {} ms\n",
                                  swaps, received, elapsed / 1000, longest / 1000);
        }

        run.Gives(Close(connection), NETWORK_SUCCESS, "closing a connection after swaps");
    }

    void CheckAutomatic(ServiceRun &run)
    {
        NetworkInterface interface = {};

        Configure(run, {.family = NETWORK_IPV4, .mode = NETWORK_OFF}, "IPv4 could not be turned off");
        run.Check(AwaitInterface(interface, [&]() { return interface.ipv4.state == NETWORK_ADDRESS_NONE; }), "the static address stayed");

        uint8_t lease[16] = {};

        PutAddress(TEST_NIC_LEASE_ADDRESS, lease);

        if (run.Check(StartDhcp(INTERFACE_NAME) == NetworkResult::SUCCESS, "DHCP could not be started") &&
            run.Check(AwaitInterface(interface, [&]() { return (interface.ipv4.state == NETWORK_ADDRESS_IN_USE) && (memcmp(interface.ipv4.bytes, lease, 4) == 0); }),
                          "no DHCP lease"))
        {
            run << "  dhcp: 10.0.2.15 leased\n";
            (void)CheckPings(run, Ipv4(TEST_NIC_PEER_ADDRESS), "ping over the lease");
        }

        uint8_t prefix[8];

        PutHalf(TEST_NIC_IPV6_PREFIX, prefix);

        const auto has_global = [&]()
        {
            for (uint32_t i = 0; i < interface.ipv6_count; i++)
            {
                if ((interface.ipv6[i].state == NETWORK_ADDRESS_IN_USE) && (memcmp(interface.ipv6[i].bytes, prefix, sizeof(prefix)) == 0))
                {
                    return true;
                }
            }

            return false;
        };

        if (Configure(run, {.family = NETWORK_IPV6, .mode = NETWORK_AUTOMATIC}, "IPv6 could not be started") &&
            run.Check(AwaitInterface(interface, has_global), "no IPv6 address from the router's prefix"))
        {
            run << "  ipv6: an address made from the router's prefix\n";
            (void)CheckPings(run, PeerIpv6(), "ping6 the peer");
            CheckStream(run, PeerIpv6(TEST_NIC_TCP_ECHO_PORT), "tcp over IPv6");
        }
    }

    //  One of the reports in 'data', which has 'length' bytes of them.

    template <typename Report>
    bool ReportAt(byte_view data, uint32_t length, size_t index, Report &report)
    {
        if ((index + 1) * sizeof(report) > length)
        {
            return false;
        }

        memcpy(&report, data.data() + index * sizeof(report), sizeof(report));

        return true;
    }

    bool Contains(minstd::string_view text, minstd::string_view part)
    {
        for (size_t i = 0; i + part.size() <= text.size(); i++)
        {
            if (text.substr(i, part.size()) == part)
            {
                return true;
            }
        }

        return false;
    }

    //  What the interface's DHCP, IPv6, neighbours, counters and trace say after CheckAutomatic().

    void CheckReports(ServiceRun &run)
    {
        line_buffer line;
        const uint32_t failures = run.Failures();
        const int64_t now = static_cast<int64_t>(NowUs() / 1000);
        const uint32_t interface = NetworkInterfaceNumber(INTERFACE_NAME).value_or(0);
        const auto ask = [&](uint32_t operation)
        {
            return AskNetwork({.operation = operation, .interface = interface}, {}, run.Receive());
        };

        NetworkAnswer answer = ask(NETWORK_DHCP);
        NetworkDhcp dhcp = {};

        run.Gives(answer, NETWORK_SUCCESS, "the DHCP report");
        run.Check(ReportAt(run.Received(), answer.reply_.length, 0, dhcp) && (dhcp.state == NETWORK_DHCP_BOUND) && (dhcp.leases == 1) &&
                      (dhcp.acquired <= now) && (now < dhcp.renew) && (dhcp.renew < dhcp.rebind) && (dhcp.rebind < dhcp.expires),
                  "the DHCP report isn't of the lease");

        answer = ask(NETWORK_IPV6_STATUS);
        NetworkIpv6Status ipv6 = {};

        run.Gives(answer, NETWORK_SUCCESS, "the IPv6 report");
        run.Check(ReportAt(run.Received(), answer.reply_.length, 0, ipv6) && (ipv6.reach == NETWORK_REACH_GLOBAL) && (ipv6.router_count == 1) &&
                      (ipv6.address_count >= 2),
                  "the IPv6 report isn't of an interface with a router");

        answer = ask(NETWORK_NEIGHBOURS);
        NetworkNeighbour neighbour = {};
        bool has_ipv4 = false;
        bool has_ipv6 = false;

        for (size_t i = 0; ReportAt(run.Received(), answer.reply_.length, i, neighbour); i++)
        {
            has_ipv4 |= (neighbour.state != NETWORK_NEIGHBOUR_RESOLVING) && (neighbour.address.family == NETWORK_IPV4);
            has_ipv6 |= (neighbour.state != NETWORK_NEIGHBOUR_RESOLVING) && (neighbour.address.family == NETWORK_IPV6);
        }

        run.Gives(answer, NETWORK_SUCCESS, "the neighbours");
        run.Check(has_ipv4 && has_ipv6, "the peer isn't a neighbour in both families");

        answer = ask(NETWORK_COUNTERS);
        NetworkCounter counter = {};
        uint32_t counters = 0;
        uint32_t counting = 0;

        for (; ReportAt(run.Received(), answer.reply_.length, counters, counter); counters++)
        {
            counting += (counter.value != 0) ? 1 : 0;
        }

        run.Gives(answer, NETWORK_SUCCESS, "the counters");
        run.Check(counting != 0, "no counter counts");

        run.Check(StartTrace(INTERFACE_NAME) == NetworkResult::SUCCESS, "a trace could not be started");
        (void)Ping(Ipv4(TEST_NIC_PEER_ADDRESS), 0);

        uint32_t frames = 0;
        bool is_ping = false;

        InspectEach<TracedFrameInformation>(INSPECT_TRACED_FRAMES, [&](const TracedFrameInformation &frame)
        {
            if ((TextOf(frame.interface_) == INTERFACE_NAME) && (frames++ == 0))
            {
                is_ping = Contains(TextOf(frame.text_), "98 bytes: IPv4 10.0.2.15 > 10.0.2.2, ttl 64, length 84, ICMP type 8 code 0 id ");
            }
        });
        run.Check(is_ping, "the first traced frame isn't the ping's");

        if (run.Failures() == failures)
        {
            run << minstd::format(line, "  reports: a lease from {}, {} IPv6 addresses, {} counters\n",
                                  minimaltcpip::ipv4_address(dhcp.server[0], dhcp.server[1], dhcp.server[2], dhcp.server[3]).to_string(), ipv6.address_count,
                                  counters);
            run << "  trace: a ping's frame, as the service describes it\n";
        }
    }

    //  The service finds the link down, then attaches to the new driver.  Its address needs no configuring again.

    void CheckDriverRestarts(ServiceRun &run)
    {
        line_buffer line;
        const uint32_t starts = ProgramNow("test-nic").starts_;
        const uint32_t driver = ProgramNow("test-nic").process_id_;
        const uint32_t service = ProgramNow("network").process_id_;
        NetworkInterface interface = {};
        TestNicReply reply = {};

        const auto recovered = [&](uint32_t expected_starts)
        {
            return Await([&]() { return ProgramNow("test-nic").starts_ == expected_starts; }) && AwaitPing();
        };

        RestartProgram("test-nic");
        run.Check(Await([&]() { return ProgramNow("test-nic").process_id_ != driver; }), "the NIC driver wasn't killed");

        const NetworkAnswer stranded =
            AskNetwork({.operation = NETWORK_PING, .address = Ipv4(TEST_NIC_PEER_ADDRESS), .length = PING_BYTES, .timeout_ms = 3000, .sequence = 0});

        if (run.Check(recovered(starts + 1), "the service didn't recover from the NIC driver's kill"))
        {
            run.Check(!stranded.Gave(NETWORK_SUCCESS) || !Settle(stranded.reply_.handle).Gave(NETWORK_SUCCESS), "a ping sent while there was no NIC driver was answered");
            (void)Close(stranded.reply_.handle);
            (void)CheckPings(run, Ipv4(TEST_NIC_PEER_ADDRESS), "ping after the NIC driver was killed");
        }

        run.Check(TestNicCall(TEST_NIC_REQUEST_BREAK_RING, TEST_NIC_BREAK_RX_HEAD, reply) == CHANNEL_SUCCESS, "the test NIC didn't break its ring");

        if (run.Check(recovered(starts + 2), "the service didn't have a broken NIC driver restarted"))
        {
            (void)CheckPings(run, Ipv4(TEST_NIC_PEER_ADDRESS), "ping after the NIC driver broke the ring protocol");
        }

        run.Check(TestNicCall(TEST_NIC_REQUEST_SET_LINK, 0, reply) == CHANNEL_SUCCESS, "the link-down request failed");
        run.Check(AwaitInterface(interface, [&]() { return interface.link_up == 0; }), "the service didn't see the link go down");
        run.Check(TestNicCall(TEST_NIC_REQUEST_SET_LINK, 1, reply) == CHANNEL_SUCCESS, "the link-up request failed");
        run.Check(recovered(starts + 2), "the service didn't see the link come up");
        run.Check(ProgramNow("network").process_id_ == service, "the service was restarted");
        run << minstd::format(line, "  the NIC driver restarted {} times, and its link went down and up, under one service\n",
                              ProgramNow("test-nic").starts_ - starts);
    }

    //  A new service has none of the old one's handles, and the kernel tells it to use DHCP again.

    void CheckReplacement(ServiceRun &run, minstd::string_view how, bool (*replace)())
    {
        line_buffer line;
        const uint32_t failures = run.Failures();
        const uint32_t before = ProgramNow("network").process_id_;
        const NetworkAnswer socket = AskNetwork({.operation = NETWORK_OPEN_UDP});
        const int64_t start = NetworkNow();
        NetworkInterface interface = {};

        run.Gives(socket, NETWORK_SUCCESS, "opening a UDP socket");
        run.Check(replace(), how);
        run.Check(Await([&]()
                        {
                            const uint32_t now = ProgramNow("network").process_id_;
                            return (now != 0) && (now != before);
                        }),
                  "no new service");
        run.Gives(Close(socket.reply_.handle), NETWORK_STALE_HANDLE, "a handle of the old service");

        const auto leased = [&]()
        {
            return Describe(interface) && (interface.ipv4_mode == NETWORK_AUTOMATIC) && (interface.ipv4.state == NETWORK_ADDRESS_IN_USE);
        };

        run.Check(Await(leased, LEASE_TIMEOUT) && AwaitPing(), "the new service has no lease, or no ping over it");

        if (run.Failures() == failures)
        {
            const NetworkDhcp dhcp = GetDhcpStatus(INTERFACE_NAME).value_or(NetworkDhcp{});

            run << minstd::format(line, "  {}: old handles are stale; the new one was told to use DHCP, and has a lease, {} ms later, with {} DISCOVER(s)\n", how,
                                  dhcp.acquired - start, dhcp.discovers);
        }
    }

    //  What was open stays open, and so does the address.

    void CheckSwaps(ServiceRun &run)
    {
        constexpr uint32_t STREAM_SWAPS = 3;
        constexpr uint32_t LISTENER_PORT = 8080;

        const uint32_t failures = run.Failures();
        NetworkInterface interface = {};

        run.Check(DeconfigureNetworkInterface(INTERFACE_NAME) == NetworkResult::SUCCESS, "tnic0 could not be deconfigured");

        if (!UseStaticAddress(run))
        {
            return;
        }

        const NetworkRequest listen = {.operation = NETWORK_LISTEN, .address = Ipv4(0, LISTENER_PORT)};
        const NetworkAnswer listener = AskNetwork(listen);
        const NetworkAnswer socket = AskNetwork({.operation = NETWORK_OPEN_UDP});

        run.Gives(listener, NETWORK_SUCCESS, "a listener");
        run.Gives(socket, NETWORK_SUCCESS, "opening a UDP socket");

        CheckStreamThroughSwaps(run, STREAM_SWAPS);

        run.Check(Describe(interface) && (interface.link_up == 1) && (interface.ipv4.state == NETWORK_ADDRESS_IN_USE), "a swap lost the link or the address");
        run.Gives(AskNetwork(listen), NETWORK_PORT_IN_USE, "listening on a port that a listener has kept");
        run.Gives(AskNetwork({.operation = NETWORK_ACCEPT, .handle = listener.reply_.handle}), NETWORK_WOULD_BLOCK, "accepting after swaps");
        run.Gives(Close(listener.reply_.handle), NETWORK_SUCCESS, "closing the listener after swaps");

        const byte_view datagram = run.Sent().first(100);

        run.Gives(AskNetwork({.operation = NETWORK_SEND, .handle = socket.reply_.handle, .address = Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_ECHO_PORT)}, datagram),
                  NETWORK_SUCCESS, "sending from a UDP socket after swaps");

        const NetworkAnswer echo =
            AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = socket.reply_.handle, .length = NETWORK_DATA_SIZE}, TIMEOUT, {}, run.Receive());

        run.Check(echo.Gave(NETWORK_SUCCESS) && equal_bytes(run.Received().first(echo.reply_.length), datagram), "no echo to a UDP socket after swaps");
        run.Gives(Close(socket.reply_.handle), NETWORK_SUCCESS, "closing the UDP socket after swaps");

        if (run.Failures() == failures)
        {
            run << "  a listener and a UDP socket were kept, and so was the address\n";
        }

        run.Check(DeconfigureNetworkInterface(INTERFACE_NAME) == NetworkResult::SUCCESS, "tnic0 could not be deconfigured");
    }

    bool Kill()
    {
        return RestartProgram("network");
    }

    bool SwapWithoutState()
    {
        return SwapAndWait("network", true);
    }

    //  A network.svc of another build may describe an interface in another layout, or not have it at all.

    bool CheckBuild(ServiceRun &run)
    {
        if (!run.Check(Await([]() { return ProgramNow("network").process_id_ != 0; }), "the service didn't start"))
        {
            return false;
        }

        const NetworkAnswer answer = AskNetwork({.operation = NETWORK_INTERFACE, .interface = 1}, {}, run.Receive());

        return run.Gives(answer, NETWORK_SUCCESS, "describing an interface") &&
               run.Check(answer.reply_.length == sizeof(NetworkInterface), "the command line and network.svc are of different builds: copy both from the same one");
    }

    void CheckService(ServiceRun &run)
    {
        line_buffer line;
        NetworkInterface interface = {};

        if (!CheckBuild(run))
        {
            return;
        }

        if (!run.Check(AwaitInterface(interface, [&]() { return interface.link_up == 1; }), "the service's link didn't come up"))
        {
            return;
        }

        const ProgramInformation status = ProgramNow("network");

        run.Check((interface.mtu == PACKET_RING_MAX_FRAME - 14) && (interface.mac[0] == 0x02) && (interface.mac[5] == 0x01), "the interface isn't the test NIC");
        run << minstd::format(line, "  service {} up, version {}, on {}\n", status.process_id_, status.version_,
                              minstd::string_view(interface.name));

        if (!UseStaticAddress(run))
        {
            return;
        }

        (void)CheckPings(run, Ipv4(TEST_NIC_PEER_ADDRESS), "ping the gateway");
        CheckUdp(run);
        CheckStream(run, Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_TCP_ECHO_PORT), "tcp stream");
        CheckTcpBlast(run);
        CheckRefusals(run);
        CheckLookup(run);
        CheckAutomatic(run);
        CheckReports(run);
        CheckDriverRestarts(run);
        CheckReplacement(run, "the service killed", Kill);
        CheckReplacement(run, "the service swapped, its state dropped", SwapWithoutState);
        CheckSwaps(run);
    }
} // namespace

void TestNetService(cli::CommandParser &, Session &session)
{
    session << "\ntest netservice: sockets of the network service at EL0, through the test NIC driver\n";

    auto sent = dynamic_new<Buffer>();
    auto received = dynamic_new<Buffer>();

    if (!sent || !received)
    {
        session << "FAIL: network service test -- no memory\n";
        return;
    }

    for (size_t i = 0; i < sent->size(); i++)
    {
        (*sent)[i] = static_cast<uint8_t>((i * 31) + (i >> 8));
    }

    ServiceRun run(session, *sent, *received);

    DeconfigureNetworkInterface(INTERFACE_NAME);
    run.Check(StartProgram("test-nic"), "the test NIC driver could not be started");

    CheckService(run);

    DeconfigureNetworkInterface(INTERFACE_NAME);
    run.Check(StopProgram("test-nic") && Await([]() { return ProgramNow("test-nic").process_id_ == 0; }), "the test NIC driver didn't stop");

    if (run.Failures() > 0)
    {
        run << "  the last swap of the service that failed: '" << TextOf(ProgramNow("network").last_swap_failure_) << "'\n";
    }

    run.End("network service test");
}
