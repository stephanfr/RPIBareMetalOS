// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <format>
#include <memory>

#include "cli/hello_program.h"
#include "devices/physical_timer.h"
#include "devices/wifi_chip.h"
#include "devices/wifi_proxy.h"
#include "heaps.h"
#include "net/network.h"
#include "net/network_client.h"
#include "net/ring_network_interface.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "uapi/packet_ring.h"

namespace cli::commands
{
    const CLITestNetServiceCommand CLITestNetServiceCommand::instance;

    namespace netservice_test
    {
        using minstd::byte_region;
        using minstd::byte_view;
        using minstd::chrono::microseconds;
        using minstd::chrono::milliseconds;

        constexpr milliseconds POLL(10);
        constexpr uint32_t MAX_POLLS = 1000;    //  10 s
        constexpr milliseconds TIMEOUT(10000);
        constexpr milliseconds CALL_TIMEOUT(2000);
        constexpr uint64_t BLAST_MS = 1000;
        constexpr size_t STREAM_BYTES = 65536;
        constexpr size_t BLAST_PAYLOAD = 1472;
        constexpr uint32_t UDP_ECHOES = 20;
        constexpr uint32_t PINGS = 5;
        constexpr uint32_t PING_BYTES = 56;
        constexpr uint32_t CLOSED_PORT = 81;
        constexpr uint32_t PREFIX = 24;

        //  With both NICs.

        constexpr uint32_t TEST_NIC_INTERFACE = 1;
        constexpr uint32_t WIFI_INTERFACE = 2;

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

        uint64_t NowUs()
        {
            return static_cast<uint64_t>(minstd::chrono::duration_cast<microseconds>(PhysicalTimer::Now().time_since_epoch()).count());
        }

        template <typename Condition>
        bool Await(Condition &&condition, uint32_t max_polls = MAX_POLLS)
        {
            for (uint32_t poll = 0; poll < max_polls; poll++)
            {
                if (condition())
                {
                    return true;
                }

                PhysicalTimer::Wait(POLL);
            }

            return false;
        }

        struct Session
        {
            CLISessionContext &context;
            Buffer &sent;
            Buffer &received;
            uint32_t failures = 0;

            bool Check(bool ok, minstd::string_view what)
            {
                if (!ok)
                {
                    minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                    context << minstd::format(buffer, "  FAIL: {}\n", what);
                    failures++;
                }

                return ok;
            }

            //  The answer, reported if it isn't 'expected'.

            bool Gives(const NetworkAnswer &answer, int32_t expected, minstd::string_view what)
            {
                if (!answer.Gave(expected))
                {
                    minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                    context << minstd::format(buffer, "  FAIL: {}: channel {}, result {}\n", what, answer.channel_, answer.reply_.result);
                    failures++;
                }

                return answer.Gave(expected);
            }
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
            size_t length = 0;

            return GetChannel(ChannelId::TEST_NIC).Call(&request, sizeof(request), &reply, sizeof(reply), length, CALL_TIMEOUT);
        }

        bool Describe(NetworkInterface &interface, uint32_t number = TEST_NIC_INTERFACE)
        {
            minstd::array<uint8_t, sizeof(NetworkInterface)> bytes;
            const NetworkAnswer answer = AskNetwork({.operation = NETWORK_INTERFACE, .interface = number}, {}, byte_region(bytes));

            if (!answer.Gave(NETWORK_SUCCESS) || (answer.reply_.length != sizeof(interface)))
            {
                return false;
            }

            memcpy(&interface, bytes.data(), sizeof(interface));

            return true;
        }

        template <typename Condition>
        bool AwaitInterface(NetworkInterface &interface, Condition &&condition)
        {
            return Await([&]() { return Describe(interface) && condition(); });
        }

        NetworkAnswer Configure(const NetworkConfiguration &configuration, uint32_t number = TEST_NIC_INTERFACE)
        {
            return AskNetwork({.operation = NETWORK_CONFIGURE, .interface = number},
                              byte_view(reinterpret_cast<const uint8_t *>(&configuration), sizeof(configuration)));
        }

        bool UseStaticAddress(Session &session)
        {
            NetworkConfiguration configuration = {.family = NETWORK_IPV4, .mode = NETWORK_STATIC, .prefix_length = PREFIX, .address = {}, .gateway = {}, .dns_server = {}};
            NetworkInterface interface = {};

            PutAddress(TEST_NIC_LEASE_ADDRESS, configuration.address);
            PutAddress(TEST_NIC_PEER_ADDRESS, configuration.gateway);
            PutAddress(TEST_NIC_PEER_ADDRESS, configuration.dns_server);

            return session.Gives(Configure(configuration), NETWORK_SUCCESS, "configuring a static address") &&
                   session.Check(AwaitInterface(interface, [&]() { return interface.ipv4.state == NETWORK_ADDRESS_IN_USE; }), "the static address never came into use");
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

                PhysicalTimer::Wait(POLL);
            }

            return false;
        }

        bool CheckPings(Session &session, const NetworkAddress &address, minstd::string_view what)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            uint32_t answered = 0;
            int64_t least = INT64_MAX;

            for (uint32_t i = 0; i < PINGS; i++)
            {
                const int64_t time = Ping(address, i);

                answered += (time >= 0) ? 1 : 0;
                least = (time >= 0) ? minstd::min(least, time) : least;
            }

            if (!session.Check(answered == PINGS, what))
            {
                return false;
            }

            session.context << minstd::format(buffer, "  {}: {} of {} replied, {} us at best\n", what, answered, PINGS, least);

            return true;
        }

        //  A connection that is open, or 0.

        uint64_t Connect(Session &session, const NetworkAddress &address)
        {
            const NetworkAnswer opened = AskNetwork({.operation = NETWORK_CONNECT, .address = address});

            if (!session.Gives(opened, NETWORK_SUCCESS, "a connect") ||
                !session.Gives(Settle(opened.reply_.handle), NETWORK_SUCCESS, "a connection being made"))
            {
                return 0;
            }

            return opened.reply_.handle;
        }

        void CheckUdp(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const NetworkAnswer opened = AskNetwork({.operation = NETWORK_OPEN_UDP});
            uint32_t intact = 0;

            if (!session.Gives(opened, NETWORK_SUCCESS, "opening a UDP socket"))
            {
                return;
            }

            const uint64_t socket = opened.reply_.handle;

            for (uint32_t i = 0; i < UDP_ECHOES; i++)
            {
                const byte_view datagram = byte_view(session.sent).subview(i).first(1 + (i * 77) % 1400);
                const NetworkAnswer sent =
                    AskNetwork({.operation = NETWORK_SEND, .handle = socket, .address = Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_ECHO_PORT)}, datagram);
                const NetworkAnswer echo =
                    AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = socket, .length = NETWORK_DATA_SIZE}, TIMEOUT, {}, byte_region(session.received));

                intact += (sent.Gave(NETWORK_SUCCESS) && echo.Gave(NETWORK_SUCCESS) && (echo.reply_.address.port == TEST_NIC_ECHO_PORT) &&
                           equal_bytes(byte_view(session.received).first(echo.reply_.length), datagram))
                              ? 1
                              : 0;
            }

            if (session.Check(intact == UDP_ECHOES, "UDP echoes were lost or altered"))
            {
                session.context << minstd::format(buffer, "  udp echo: {} datagrams back intact\n", intact);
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
                const NetworkAnswer sent = AskNetwork(datagram, byte_view(session.sent).first(BLAST_PAYLOAD));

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

            if (session.Check(ok && (count > 0), "the UDP blast failed"))
            {
                session.context << minstd::format(buffer, "  udp blast: {} datagrams in {} ms, the ring full {} time(s), for {} us at most\n", count, (NowUs() - start) / 1000,
                                                  full, longest_full);
            }

            session.Gives(Close(socket), NETWORK_SUCCESS, "closing a UDP socket");
        }

        void CheckStream(Session &session, const NetworkAddress &address, minstd::string_view label)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint64_t connection = Connect(session, address);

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
                    const NetworkAnswer queued = AskNetwork({.operation = NETWORK_SEND, .handle = connection}, byte_view(session.sent).subview(sent));

                    sent += queued.reply_.size;
                    intact = queued.Gave(NETWORK_SUCCESS) || queued.Gave(NETWORK_WOULD_BLOCK);

                    if (sent == STREAM_BYTES)
                    {
                        session.Gives(AskNetwork({.operation = NETWORK_SHUTDOWN, .handle = connection}), NETWORK_SUCCESS, "a shutdown");
                    }
                }

                read = AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = connection, .length = NETWORK_DATA_SIZE}, milliseconds((sent < STREAM_BYTES) ? 10 : 1000),
                                    {}, byte_region(session.received));

                if (read.Gave(NETWORK_SUCCESS))
                {
                    intact = intact && equal_bytes(byte_view(session.received).first(read.reply_.length), byte_view(session.sent).subview(received).first(read.reply_.length));
                    received += read.reply_.length;
                }
                else
                {
                    intact = intact && (read.Gave(NETWORK_WOULD_BLOCK) || read.Gave(NETWORK_ENDED));
                }
            }

            const uint64_t elapsed = NowUs() - start;

            if (session.Check(intact, "a stream's echo failed, or wasn't what was sent") &&
                session.Check(received == STREAM_BYTES, "a stream's echo stopped short") &&
                session.Check(Await([&]() { return AskNetwork({.operation = NETWORK_STATE, .handle = connection}).Gave(NETWORK_ENDED); }), "a stream didn't end"))
            {
                session.context << minstd::format(buffer, "  {}: {} bytes echoed, in order, in {} ms\n", label, received, elapsed / 1000);
            }

            session.Gives(Close(connection), NETWORK_SUCCESS, "closing a connection");
        }

        void CheckTcpBlast(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply before = {};
            TestNicReply after = {};

            session.Check(TestNicCall(TEST_NIC_REQUEST_COUNTERS, 0, before) == CHANNEL_SUCCESS, "the test NIC gave no counters");

            const uint64_t connection = Connect(session, Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_TCP_DISCARD_PORT));

            if (connection == 0)
            {
                return;
            }

            const uint64_t start = NowUs();
            uint64_t bytes = 0;
            bool ok = true;

            while (ok && (NowUs() - start < BLAST_MS * 1000))
            {
                const NetworkAnswer sent = AwaitNetwork({.operation = NETWORK_SEND, .handle = connection}, TIMEOUT, byte_view(session.sent));

                ok = sent.Gave(NETWORK_SUCCESS);
                bytes += sent.reply_.size;
            }

            session.Check(ok, "the TCP blast failed");
            session.Gives(AskNetwork({.operation = NETWORK_SHUTDOWN, .handle = connection}), NETWORK_SUCCESS, "a shutdown");
            session.Check(Await([&]() { return AskNetwork({.operation = NETWORK_STATE, .handle = connection}).Gave(NETWORK_ENDED); }), "the blast's connection didn't end");

            const uint64_t elapsed = NowUs() - start;

            session.Gives(Close(connection), NETWORK_SUCCESS, "closing a connection");
            session.Check(TestNicCall(TEST_NIC_REQUEST_COUNTERS, 0, after) == CHANNEL_SUCCESS, "the test NIC gave no counters");

            if (session.Check(after.tcp_bytes_received - before.tcp_bytes_received == static_cast<uint32_t>(bytes), "the peer didn't get what the blast sent"))
            {
                session.context << minstd::format(buffer, "  tcp blast: {} bytes in {} ms, all acknowledged\n", bytes, elapsed / 1000);
            }
        }

        void CheckRefusals(Session &session)
        {
            const NetworkAnswer opened = AskNetwork({.operation = NETWORK_CONNECT, .address = Ipv4(TEST_NIC_PEER_ADDRESS, CLOSED_PORT)});

            session.Gives(opened, NETWORK_SUCCESS, "a connect to a closed port");
            session.Gives(Settle(opened.reply_.handle), NETWORK_REFUSED, "a closed port");
            session.Gives(Close(opened.reply_.handle), NETWORK_SUCCESS, "closing a refused connection");
            session.Gives(Close(opened.reply_.handle), NETWORK_BAD_HANDLE, "closing it again");

            const uint32_t short_request = 0;
            NetworkReply reply = {};
            size_t length = 0;

            session.Check((GetChannel(ChannelId::NETWORK).Call(&short_request, sizeof(short_request), &reply, sizeof(reply), length, CALL_TIMEOUT) == CHANNEL_SUCCESS) &&
                              (reply.result == NETWORK_BAD_REQUEST),
                          "a request too short was not refused");
            session.context << "  a closed port refused the connection; bad requests refused\n";
        }

        void CheckLookup(Session &session)
        {
            NetworkRequest request = {.operation = NETWORK_LOOKUP, .name_length = sizeof(TEST_NIC_DNS_NAME) - 1, .name = TEST_NIC_DNS_NAME};
            NetworkAnswer opened = AskNetwork(request);
            const NetworkAddress expected = Ipv4(TEST_NIC_PEER_ADDRESS);

            const bool found = session.Gives(Settle(opened.reply_.handle, byte_region(session.received)), NETWORK_SUCCESS, "a lookup") &&
                               session.Check(memcmp(session.received.data(), &expected, sizeof(expected)) == 0, "a lookup gave the wrong address");

            session.Gives(Close(opened.reply_.handle), NETWORK_SUCCESS, "closing a lookup");

            request.name[0] = 'x';
            opened = AskNetwork(request);

            if (session.Gives(Settle(opened.reply_.handle), NETWORK_NOT_FOUND, "a name that doesn't exist") && found)
            {
                session.context << "  lookup: " TEST_NIC_DNS_NAME " is 10.0.2.2, another name isn't there\n";
            }

            session.Gives(Close(opened.reply_.handle), NETWORK_SUCCESS, "closing a lookup");
        }

        //  hello.bin, as a client.  The first exits with connections open, which the others can only have once they are closed.

        void CheckProgram(Session &session)
        {
            constexpr uint32_t CASE = 27;
            constexpr uint32_t LEAVES_THEM_OPEN = 1;
            const ChannelGrants grants = {.calls_ = CapabilityFor(ChannelId::NETWORK)};
            const uint32_t failures = session.failures;

            session.Check(HelloProgram(session.context, "socket client", CASE, LEAVES_THEM_OPEN, grants).Finish() == 0, "the first program failed");
            session.Check(HelloProgram(session.context, "socket client", CASE, LEAVES_THEM_OPEN, grants).Finish() == 0, "the second program failed");
            session.Check(HelloProgram(session.context, "socket client", CASE, 0, grants).Finish() == 0, "the third program failed");

            if (session.failures == failures)
            {
                session.context << "  a program: kept to its share, its stream echoed intact, and what two others left open was closed\n";
            }
        }

        void CheckAutomatic(Session &session)
        {
            NetworkInterface interface = {};

            session.Gives(Configure({.family = NETWORK_IPV4, .mode = NETWORK_OFF}), NETWORK_SUCCESS, "turning IPv4 off");
            session.Check(AwaitInterface(interface, [&]() { return interface.ipv4.state == NETWORK_ADDRESS_NONE; }), "the static address stayed");

            uint8_t lease[16] = {};

            PutAddress(TEST_NIC_LEASE_ADDRESS, lease);

            if (session.Gives(Configure({.family = NETWORK_IPV4, .mode = NETWORK_AUTOMATIC}), NETWORK_SUCCESS, "starting DHCP") &&
                session.Check(AwaitInterface(interface, [&]() { return (interface.ipv4.state == NETWORK_ADDRESS_IN_USE) && (memcmp(interface.ipv4.bytes, lease, 4) == 0); }),
                              "no DHCP lease"))
            {
                session.context << "  dhcp: 10.0.2.15 leased\n";
                (void)CheckPings(session, Ipv4(TEST_NIC_PEER_ADDRESS), "ping over the lease");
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

            if (session.Gives(Configure({.family = NETWORK_IPV6, .mode = NETWORK_AUTOMATIC}), NETWORK_SUCCESS, "starting IPv6") &&
                session.Check(AwaitInterface(interface, has_global), "no IPv6 address from the router's prefix"))
            {
                session.context << "  ipv6: an address made from the router's prefix\n";
                (void)CheckPings(session, PeerIpv6(), "ping6 the peer");
                CheckStream(session, PeerIpv6(TEST_NIC_TCP_ECHO_PORT), "tcp over IPv6");
            }
        }

        //  One of the reports in 'data', which has 'length' bytes of them.

        template <typename Report>
        bool ReportAt(const Buffer &data, uint32_t length, size_t index, Report &report)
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

        void CheckReports(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t failures = session.failures;
            const int64_t now = static_cast<int64_t>(NowUs() / 1000);
            const auto ask = [&](uint32_t operation, uint32_t sequence = 0)
            {
                return AskNetwork({.operation = operation, .interface = TEST_NIC_INTERFACE, .sequence = sequence}, {}, byte_region(session.received));
            };

            NetworkAnswer answer = ask(NETWORK_DHCP);
            NetworkDhcp dhcp = {};

            session.Gives(answer, NETWORK_SUCCESS, "the DHCP report");
            session.Check(ReportAt(session.received, answer.reply_.length, 0, dhcp) && (dhcp.state == NETWORK_DHCP_BOUND) && (dhcp.leases == 1) &&
                              (dhcp.acquired <= now) && (now < dhcp.renew) && (dhcp.renew < dhcp.rebind) && (dhcp.rebind < dhcp.expires),
                          "the DHCP report isn't of the lease");

            answer = ask(NETWORK_IPV6_STATUS);
            NetworkIpv6Status ipv6 = {};

            session.Gives(answer, NETWORK_SUCCESS, "the IPv6 report");
            session.Check(ReportAt(session.received, answer.reply_.length, 0, ipv6) && (ipv6.reach == NETWORK_REACH_GLOBAL) && (ipv6.router_count == 1) &&
                              (ipv6.address_count >= 2),
                          "the IPv6 report isn't of an interface with a router");

            answer = ask(NETWORK_NEIGHBOURS);
            NetworkNeighbour neighbour = {};
            bool has_ipv4 = false;
            bool has_ipv6 = false;

            for (size_t i = 0; ReportAt(session.received, answer.reply_.length, i, neighbour); i++)
            {
                has_ipv4 |= (neighbour.state != NETWORK_NEIGHBOUR_RESOLVING) && (neighbour.address.family == NETWORK_IPV4);
                has_ipv6 |= (neighbour.state != NETWORK_NEIGHBOUR_RESOLVING) && (neighbour.address.family == NETWORK_IPV6);
            }

            session.Gives(answer, NETWORK_SUCCESS, "the neighbours");
            session.Check(has_ipv4 && has_ipv6, "the peer isn't a neighbour in both families");

            answer = ask(NETWORK_COUNTERS);
            NetworkCounter counter = {};
            uint32_t counters = 0;
            uint32_t counting = 0;

            for (; ReportAt(session.received, answer.reply_.length, counters, counter); counters++)
            {
                counting += (counter.value != 0) ? 1 : 0;
            }

            session.Gives(answer, NETWORK_SUCCESS, "the counters");
            session.Check(counting != 0, "no counter counts");

            session.Gives(ask(NETWORK_TRACE), NETWORK_SUCCESS, "starting a trace");
            (void)Ping(Ipv4(TEST_NIC_PEER_ADDRESS), 0);

            answer = ask(NETWORK_TRACED);
            session.Gives(answer, NETWORK_SUCCESS, "a traced frame");
            session.Check(Contains(minstd::string_view(reinterpret_cast<const char *>(session.received.data()), answer.reply_.length),
                                   "98 bytes: IPv4 10.0.2.15 > 10.0.2.2, ttl 64, length 84, ICMP type 8 code 0 id "),
                          "the first traced frame isn't the ping's");

            if (session.failures == failures)
            {
                session.context << minstd::format(buffer, "  reports: a lease from {}, {} IPv6 addresses, {} counters\n",
                                                  minimaltcpip::ipv4_address(dhcp.server[0], dhcp.server[1], dhcp.server[2], dhcp.server[3]).to_string(), ipv6.address_count,
                                                  counters);
                session.context << "  trace: a ping's frame, as the service describes it\n";
            }
        }

        //  The service finds the link down, then attaches to the new driver.  Its address needs no configuring again.

        void CheckDriverRestarts(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t starts = GetDriverStatus(DriverId::TEST_NIC).starts;
            const uint32_t service = GetDriverStatus(DriverId::NETWORK).process_id;
            NetworkInterface interface = {};
            TestNicReply reply = {};

            const auto recovered = [&](uint32_t expected_starts)
            {
                return Await([&]() { return GetDriverStatus(DriverId::TEST_NIC).starts == expected_starts; }) && AwaitPing();
            };

            RestartDriver(DriverId::TEST_NIC);
            session.Check(Await([]() { return GetChannel(ChannelId::TEST_NIC).Server() == 0; }), "the NIC driver wasn't killed");

            //  Left in the rings, where the new driver must not take it: the service hasn't attached to it.

            const NetworkAnswer stranded =
                AskNetwork({.operation = NETWORK_PING, .address = Ipv4(TEST_NIC_PEER_ADDRESS), .length = PING_BYTES, .timeout_ms = 3000, .sequence = 0});

            if (session.Check(recovered(starts + 1), "the service didn't recover from the NIC driver's kill"))
            {
                session.Gives(Settle(stranded.reply_.handle), NETWORK_TIMED_OUT, "a ping sent while there was no NIC driver");
                (void)Close(stranded.reply_.handle);
                (void)CheckPings(session, Ipv4(TEST_NIC_PEER_ADDRESS), "ping after the NIC driver was killed");
            }

            session.Check(TestNicCall(TEST_NIC_REQUEST_BREAK_RING, TEST_NIC_BREAK_RX_HEAD, reply) == CHANNEL_SUCCESS, "the test NIC didn't break its ring");

            if (session.Check(recovered(starts + 2), "the service didn't have a broken NIC driver restarted"))
            {
                (void)CheckPings(session, Ipv4(TEST_NIC_PEER_ADDRESS), "ping after the NIC driver broke the ring protocol");
            }

            session.Check(TestNicCall(TEST_NIC_REQUEST_SET_LINK, 0, reply) == CHANNEL_SUCCESS, "the link-down request failed");
            session.Check(AwaitInterface(interface, [&]() { return interface.link_up == 0; }), "the service didn't see the link go down");
            session.Check(TestNicCall(TEST_NIC_REQUEST_SET_LINK, 1, reply) == CHANNEL_SUCCESS, "the link-up request failed");
            session.Check(recovered(starts + 2), "the service didn't see the link come up");
            session.Check(GetDriverStatus(DriverId::NETWORK).process_id == service, "the service was restarted");
            session.context << minstd::format(buffer, "  the NIC driver restarted {} times, and its link went down and up, under one service\n",
                                              GetDriverStatus(DriverId::TEST_NIC).starts - starts);
        }

        //  A new service has neither the old one's handles nor its settings.

        void CheckReplacement(Session &session, minstd::string_view how, bool (*replace)())
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t failures = session.failures;
            const uint32_t before = GetDriverStatus(DriverId::NETWORK).process_id;
            const NetworkAnswer socket = AskNetwork({.operation = NETWORK_OPEN_UDP});
            NetworkInterface interface = {};

            session.Gives(socket, NETWORK_SUCCESS, "opening a UDP socket");
            session.Check(replace(), how);
            session.Check(Await([&]()
                                {
                                    const DriverStatus status = GetDriverStatus(DriverId::NETWORK);
                                    return (status.state == DriverState::RUNNING) && (status.process_id != before) &&
                                           (GetChannel(ChannelId::NETWORK).Server() == status.process_id);
                                }),
                          "no new service");
            session.Gives(Close(socket.reply_.handle), NETWORK_STALE_HANDLE, "a handle of the old service");

            if (session.Check(AwaitInterface(interface, [&]() { return interface.link_up == 1; }), "the new service has no link") && UseStaticAddress(session) &&
                (Ping(Ipv4(TEST_NIC_PEER_ADDRESS), 0) >= 0) && (session.failures == failures))
            {
                session.context << minstd::format(buffer, "  {}: old handles are stale, and the new service works\n", how);
            }
            else
            {
                session.Check(session.failures != failures, "no ping after the service was replaced");
            }
        }

        bool Kill()
        {
            RestartDriver(DriverId::NETWORK);
            return true;
        }

        bool SwapAndWait(DriverId driver)
        {
            const DriverStatus before = GetDriverStatus(driver);

            return SwapDriver(driver) &&
                   Await([&]()
                         {
                             const DriverStatus now = GetDriverStatus(driver);
                             return now.swaps + now.failed_swaps != before.swaps + before.failed_swaps;
                         }) &&
                   (GetDriverStatus(driver).swaps == before.swaps + 1);
        }

        bool Swap()
        {
            return SwapAndWait(DriverId::NETWORK);
        }

        bool ServiceRuns()
        {
            const DriverStatus status = GetDriverStatus(DriverId::NETWORK);

            return (status.state == DriverState::RUNNING) && (GetChannel(ChannelId::NETWORK).Server() == status.process_id);
        }

        //  A network.drv of another build may describe an interface in another layout, or not have it at all.

        bool CheckBuild(Session &session, uint32_t number)
        {
            if (!session.Check(Await(ServiceRuns), "the service didn't start"))
            {
                return false;
            }

            const NetworkAnswer answer = AskNetwork({.operation = NETWORK_INTERFACE, .interface = number}, {}, byte_region(session.received));

            return session.Gives(answer, NETWORK_SUCCESS, "describing an interface, which an old network.drv may not have") &&
                   session.Check(answer.reply_.length == sizeof(NetworkInterface),
                                 "this kernel and network.drv are of different builds: copy both from the same one");
        }

        void CheckService(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            NetworkInterface interface = {};

            if (!CheckBuild(session, TEST_NIC_INTERFACE))
            {
                return;
            }

            if (!session.Check(AwaitInterface(interface, [&]() { return interface.link_up == 1; }), "the service's link didn't come up"))
            {
                return;
            }

            const DriverStatus status = GetDriverStatus(DriverId::NETWORK);

            session.Check((interface.mtu == PACKET_RING_MAX_FRAME - 14) && (interface.mac[0] == 0x02) && (interface.mac[5] == 0x01), "the interface isn't the test NIC");
            session.context << minstd::format(buffer, "  service {} up, version {}, on {}\n", status.process_id, status.version,
                                              minstd::string_view(interface.name));

            if (!UseStaticAddress(session))
            {
                return;
            }

            (void)CheckPings(session, Ipv4(TEST_NIC_PEER_ADDRESS), "ping the gateway");
            CheckUdp(session);
            CheckStream(session, Ipv4(TEST_NIC_PEER_ADDRESS, TEST_NIC_TCP_ECHO_PORT), "tcp stream");
            CheckTcpBlast(session);
            CheckRefusals(session);
            CheckLookup(session);
            CheckProgram(session);
            CheckAutomatic(session);
            CheckReports(session);
            CheckDriverRestarts(session);
            CheckReplacement(session, "the service killed", Kill);
            CheckReplacement(session, "the service swapped", Swap);
        }

        //  Over the air: the odd ping may be lost, and a driver that starts again joins again.

        constexpr uint32_t WIFI_PINGS_NEEDED = 3;
        constexpr uint32_t WIFI_POLLS = 9000;               //  90 s
        constexpr uint64_t WIFI_PING_WAIT_US = 30000000;    //  the lease is asked for again, and its address checked
        constexpr uint32_t HTTP_PORT = 80;
        constexpr const char WIFI_NAME[] = "one.one.one.one";

        //  The kernel's stack has the network, with a lease.

        bool KernelHasWiFi(minimaltcpip::network_stack::configuration &lease)
        {
            const RingNetworkInterfaceResult nic = GetWiFiInterface();
            const ConfigurationResult configuration = GetNetworkInterfaceConfiguration(WIFI_INTERFACE_NAME);

            if (!nic || !nic->link_up() || !configuration || configuration->ip_address_.is_unspecified())
            {
                return false;
            }

            lease = *configuration;

            return true;
        }

        void CheckWiFiPings(Session &session, const NetworkAddress &peer, minstd::string_view what)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            uint32_t answered = 0;
            int64_t least = INT64_MAX;

            for (uint32_t i = 0; i < PINGS; i++)
            {
                const int64_t time = Ping(peer, i, 2000, WIFI_INTERFACE);

                answered += (time >= 0) ? 1 : 0;
                least = (time >= 0) ? minstd::min(least, time) : least;
            }

            if (session.Check(answered >= WIFI_PINGS_NEEDED, what))
            {
                session.context << minstd::format(buffer, "  {}: {} of {} replied, {} us at best\n", what, answered, PINGS, least);
            }
        }

        bool LeaseWiFi(Session &session, NetworkInterface &interface)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint64_t start = NowUs();

            if (!session.Check(Await([&]() { return Describe(interface, WIFI_INTERFACE) && (interface.link_up == 1); }), "wlan0 has no link") ||
                !session.Gives(Configure({.family = NETWORK_IPV4, .mode = NETWORK_AUTOMATIC}, WIFI_INTERFACE), NETWORK_SUCCESS, "starting DHCP on wlan0") ||
                !session.Check(Await([&]() { return Describe(interface, WIFI_INTERFACE) && (interface.ipv4.state == NETWORK_ADDRESS_IN_USE); }, 3 * MAX_POLLS),
                               "no DHCP lease on wlan0"))
            {
                return false;
            }

            session.context << minstd::format(buffer, "  wlan0: {}.{}.{}.{} leased, {} ms after the service started\n", interface.ipv4.bytes[0],
                                              interface.ipv4.bytes[1], interface.ipv4.bytes[2], interface.ipv4.bytes[3], (NowUs() - start) / 1000);

            return true;
        }

        //  A name from the network's DNS server, then a web server's answer, which a firewall may prevent.

        void CheckInternet(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            NetworkRequest request = {.operation = NETWORK_LOOKUP, .interface = WIFI_INTERFACE, .name_length = sizeof(WIFI_NAME) - 1};

            memcpy(request.name, WIFI_NAME, sizeof(WIFI_NAME) - 1);

            const NetworkAnswer lookup = AskNetwork(request);
            const bool found = session.Gives(Settle(lookup.reply_.handle, byte_region(session.received)), NETWORK_SUCCESS, "a lookup over WiFi");
            NetworkAddress server;

            memcpy(&server, session.received.data(), sizeof(server));
            (void)Close(lookup.reply_.handle);

            if (!found)
            {
                return;
            }

            server.port = HTTP_PORT;

            const NetworkAnswer connection = AskNetwork({.operation = NETWORK_CONNECT, .interface = WIFI_INTERFACE, .address = server});
            constexpr const char ASK[] = "HEAD / HTTP/1.0\r\n\r\n";
            NetworkAnswer answer = Settle(connection.reply_.handle);

            if (answer.Gave(NETWORK_SUCCESS))
            {
                (void)AwaitNetwork({.operation = NETWORK_SEND, .handle = connection.reply_.handle}, TIMEOUT,
                                   byte_view(reinterpret_cast<const uint8_t *>(ASK), sizeof(ASK) - 1));
                answer = AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = connection.reply_.handle, .length = NETWORK_DATA_SIZE}, TIMEOUT, {},
                                      byte_region(session.received));
            }

            (void)Close(connection.reply_.handle);
            session.context << minstd::format(buffer, "  lookup: {} found; its web server's answer: {} bytes, result {}{}\n", WIFI_NAME, answer.reply_.length,
                                              answer.reply_.result, answer.Gave(NETWORK_SUCCESS) ? "" : " (not a failure: a firewall may prevent it)");
        }

        //  The link drops, as the chip starts again, and the service attaches to the new driver and keeps its address.

        void CheckWiFiDriverReplaced(Session &session, const NetworkAddress &peer, const NetworkInterface &before, minstd::string_view how, bool (*replace)())
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t service = GetDriverStatus(DriverId::NETWORK).process_id;
            const uint32_t driver = GetDriverStatus(DriverId::WIFI).process_id;
            const uint64_t start = NowUs();
            NetworkInterface interface = {};

            session.Check(replace(), how);
            session.Check(Await([&]() { return Describe(interface, WIFI_INTERFACE) && (interface.link_up == 0); }), "wlan0's link stayed up without its driver");

            if (!session.Check(Await([&]() { return Describe(interface, WIFI_INTERFACE) && (interface.link_up == 1); }, WIFI_POLLS), "wlan0's link never came back") ||
                !session.Check(AwaitPing(peer, WIFI_INTERFACE, WIFI_PING_WAIT_US), "no ping came back over wlan0"))
            {
                return;
            }

            const uint64_t elapsed_ms = (NowUs() - start) / 1000;

            session.context << minstd::format(buffer, "  {}: pings back after {} ms\n", how, elapsed_ms);
            session.Check(GetDriverStatus(DriverId::WIFI).process_id != driver, "the same WiFi driver is still running");
            session.Check(GetDriverStatus(DriverId::NETWORK).process_id == service, "the service was restarted");
            session.Check(Describe(interface, WIFI_INTERFACE) && (memcmp(interface.ipv4.bytes, before.ipv4.bytes, 4) == 0), "wlan0 didn't keep its address");
            CheckWiFiPings(session, peer, "ping over WiFi after it");
        }

        bool KillWiFiDriver()
        {
            RestartDriver(DriverId::WIFI);
            return true;
        }

        bool SwapWiFiDriver()
        {
            return SwapAndWait(DriverId::WIFI);
        }

        //  Both NICs under one service.  'peer' answers pings: the gateway, if it is unspecified.

        void CheckWiFi(Session &session, minimaltcpip::ipv4_address peer, const minimaltcpip::network_stack::configuration &kernels)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            NetworkInterface interface = {};

            if (!CheckBuild(session, WIFI_INTERFACE))
            {
                return;
            }

            session.context << minstd::format(buffer, "  service version {}, WiFi driver version {}\n", GetDriverStatus(DriverId::NETWORK).version,
                                              GetDriverStatus(DriverId::WIFI).version);

            if (!LeaseWiFi(session, interface))
            {
                return;
            }

            session.Check(!GetWiFiInterface()->link_up(), "the kernel's stack still has wlan0");
            session.Check(minimaltcpip::mac_address(interface.mac) == GetWiFiInterface()->address(), "wlan0 has another MAC");

            peer = peer.is_unspecified() ? kernels.gateway_ip_address_ : peer;

            const NetworkAddress target = Ipv4(peer.value());

            CheckWiFiPings(session, target, "ping over WiFi");

            if (UseStaticAddress(session))
            {
                (void)CheckPings(session, Ipv4(TEST_NIC_PEER_ADDRESS), "ping the test NIC's peer, under the same service");
            }

            CheckInternet(session);
            CheckWiFiDriverReplaced(session, target, interface, "the WiFi driver swapped", SwapWiFiDriver);
            CheckWiFiDriverReplaced(session, target, interface, "the WiFi driver killed", KillWiFiDriver);

            //  The driver keeps the network joined for the next service.

            const uint32_t driver = GetDriverStatus(DriverId::WIFI).process_id;
            const uint32_t service = GetDriverStatus(DriverId::NETWORK).process_id;

            RestartDriver(DriverId::NETWORK);

            if (session.Check(Await([&]() { return ServiceRuns() && (GetDriverStatus(DriverId::NETWORK).process_id != service); }), "no new service") &&
                LeaseWiFi(session, interface))
            {
                CheckWiFiPings(session, target, "ping over WiFi from a new service");
            }

            session.Check(GetDriverStatus(DriverId::WIFI).process_id == driver, "the WiFi driver was restarted");
        }

        void RunWiFi(Session &session, minimaltcpip::ipv4_address peer)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            minimaltcpip::network_stack::configuration kernels;

            if (!session.Check(GetWiFiLinkStatus().wanted, "no network to join: put one in /wifi.txt, or `wifi join` one") ||
                !session.Check(Await([&]() { return KernelHasWiFi(kernels); }, WIFI_POLLS), "the kernel's stack never had a lease on wlan0"))
            {
                return;
            }

            SetNetworkServiceNics(NETWORK_ARGUMENT_TEST_NIC | NETWORK_ARGUMENT_WIFI);
            StartDriver(DriverId::TEST_NIC);
            StartDriver(DriverId::NETWORK);

            CheckWiFi(session, peer, kernels);

            StopDriver(DriverId::NETWORK);
            SetNetworkServiceNics(NETWORK_ARGUMENT_TEST_NIC);
            session.Check(Await([]() { return !RingsTaken(ChannelId::WIFI) && (GetChannel(ChannelId::NETWORK).Server() == 0); }), "the service didn't stop");
            StopDriver(DriverId::TEST_NIC);
            session.Check(Await([]() { return GetChannel(ChannelId::TEST_NIC).Server() == 0; }), "the test NIC driver didn't stop");

            //  Only a driver that starts afresh gives the rings back.

            const uint64_t start = NowUs();

            RestartDriver(DriverId::WIFI);

            if (session.Check(Await([&]() { return KernelHasWiFi(kernels); }, WIFI_POLLS), "the kernel's stack didn't get wlan0 back"))
            {
                session.context << minstd::format(buffer, "  the kernel's stack has wlan0 again, after {} ms\n", (NowUs() - start) / 1000);
            }
        }
    } // namespace netservice_test

    void CLITestNetServiceCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        using namespace netservice_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        const char *const nic = parser.NextToken();
        const bool wifi = (nic != nullptr) && (minstd::string_view(nic) == minstd::string_view("wifi"));
        const char *const peer = wifi ? parser.NextToken() : nullptr;
        const minimaltcpip::ipv4_address::parse_result address =
            (peer != nullptr) ? minimaltcpip::ipv4_address::from_string(minstd::string_view(peer)) : minimaltcpip::ipv4_address();

        if (((nic != nullptr) && !wifi) || !address)
        {
            context << "Usage: test netservice [wifi [PEER]]: PEER an address that answers pings, the gateway by default\n";
            return;
        }

        if (wifi && !WiFiPresent())
        {
            context << "test netservice: no WiFi chip here\n";
            return;
        }

        context << (wifi ? "\ntest netservice: the network service at EL0 over WiFi, its driver swapped and killed\n"
                         : "\ntest netservice: sockets of the network service at EL0, through the test NIC driver\n");

        auto sent = dynamic_new<Buffer>();
        auto received = dynamic_new<Buffer>();

        if (!sent || !received)
        {
            context << "FAIL: network service test -- no memory\n";
            return;
        }

        for (size_t i = 0; i < sent->size(); i++)
        {
            (*sent)[i] = static_cast<uint8_t>((i * 31) + (i >> 8));
        }

        Session session{context, *sent, *received};

        DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME); //  the service is to have the NIC

        if (wifi)
        {
            RunWiFi(session, *address);
        }
        else
        {
            StartDriver(DriverId::TEST_NIC);
            StartDriver(DriverId::NETWORK);

            CheckService(session);

            StopDriver(DriverId::NETWORK);
            session.Check(Await([]() { return !RingsTaken(ChannelId::TEST_NIC) && (GetChannel(ChannelId::NETWORK).Server() == 0); }), "the service didn't stop");
            StopDriver(DriverId::TEST_NIC);
            session.Check(Await([]() { return GetChannel(ChannelId::TEST_NIC).Server() == 0; }), "the test NIC driver didn't stop");
        }

        if (session.failures == 0)
        {
            context << "PASS: network service test\n";
        }
        else
        {
            context << minstd::format(buffer, "FAIL: network service test -- {} check(s) failed\n", session.failures);
        }
    }
} // namespace cli::commands
