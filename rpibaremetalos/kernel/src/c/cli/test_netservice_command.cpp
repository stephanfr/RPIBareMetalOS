// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <format>
#include <memory>

#include "cli/hello_program.h"
#include "devices/physical_timer.h"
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
        bool Await(Condition &&condition)
        {
            for (uint32_t poll = 0; poll < MAX_POLLS; poll++)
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

        bool Describe(NetworkInterface &interface)
        {
            minstd::array<uint8_t, sizeof(NetworkInterface)> bytes;
            const NetworkAnswer answer = AskNetwork({.operation = NETWORK_INTERFACE, .interface = 1}, {}, byte_region(bytes));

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

        NetworkAnswer Configure(const NetworkConfiguration &configuration)
        {
            return AskNetwork({.operation = NETWORK_CONFIGURE, .interface = 1},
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

        int64_t Ping(const NetworkAddress &address, uint32_t sequence, uint32_t timeout_ms = 2000)
        {
            const uint64_t start = NowUs();
            const NetworkAnswer opened =
                AskNetwork({.operation = NETWORK_PING, .address = address, .length = PING_BYTES, .timeout_ms = timeout_ms, .sequence = sequence});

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

        bool AwaitPing()
        {
            const uint64_t start = NowUs();

            while (NowUs() - start < 10000000)
            {
                if (Ping(Ipv4(TEST_NIC_PEER_ADDRESS), 0, 200) >= 0)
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

        bool Swap()
        {
            const DriverStatus before = GetDriverStatus(DriverId::NETWORK);

            return SwapDriver(DriverId::NETWORK) &&
                   Await([&]()
                         {
                             const DriverStatus now = GetDriverStatus(DriverId::NETWORK);
                             return now.swaps + now.failed_swaps != before.swaps + before.failed_swaps;
                         }) &&
                   (GetDriverStatus(DriverId::NETWORK).swaps == before.swaps + 1);
        }

        void CheckService(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            NetworkInterface interface = {};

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
            CheckDriverRestarts(session);
            CheckReplacement(session, "the service killed", Kill);
            CheckReplacement(session, "the service swapped", Swap);
        }
    } // namespace netservice_test

    void CLITestNetServiceCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        using namespace netservice_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        context << "\ntest netservice: sockets of the network service at EL0, through the test NIC driver\n";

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

        StartDriver(DriverId::TEST_NIC);
        StartDriver(DriverId::NETWORK);

        CheckService(session);

        StopDriver(DriverId::NETWORK);
        session.Check(Await([]() { return !RingsTaken(ChannelId::TEST_NIC) && (GetChannel(ChannelId::NETWORK).Server() == 0); }), "the service didn't stop");
        StopDriver(DriverId::TEST_NIC);
        session.Check(Await([]() { return GetChannel(ChannelId::TEST_NIC).Server() == 0; }), "the test NIC driver didn't stop");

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
