// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/hello_program.h"
#include "cli/test_command.h"

#include <format>

#include <minimaltcpip.h>

#include "devices/physical_timer.h"
#include "heaps.h"
#include "net/address_conversion.h"
#include "net/network.h"
#include "net/network_client.h"
#include "platform/address_space_layout.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"
#include "task/task_manager_impl.h"
#include "task/tasks.h"
#include "uapi/packet_ring.h"

namespace cli::commands
{
    const CLITestNetCommand CLITestNetCommand::instance;

    namespace net_test
    {
        using minimaltcpip::address_claim;
        using minimaltcpip::icmp_message;
        using minimaltcpip::ip_address;
        using minimaltcpip::ipv4_address;
        using minimaltcpip::ipv6_address;
        using minimaltcpip::mac_address;
        using minimaltcpip::network_stack;
        using minimaltcpip::tcp_endpoint;
        using minimaltcpip::tcp_port;
        using minstd::byte_buffer;
        using minstd::byte_view;
        using minstd::chrono::milliseconds;

        constexpr uint32_t POLL_MS = 10;
        constexpr uint32_t MAX_POLLS = 1000; //  10 s
        constexpr milliseconds CALL_TIMEOUT(2000);
        constexpr milliseconds BURST_TIMEOUT(60000);
        constexpr uint32_t GENERATED_FRAMES = 10000;
        constexpr uint32_t GENERATED_LENGTH = 300;
        constexpr uint32_t SERVED_CALLS = 200;

        const mac_address PEER(0x02, 0x54, 0x4E, 0x00, 0x00, 0x02);
        const mac_address NIC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x01);

        const ipv4_address KERNEL_ADDRESS(10, 0, 2, 15);
        const ipv4_address PEER_ADDRESS(TEST_NIC_PEER_ADDRESS);
        const ipv4_address REMOTE_ADDRESS(198, 51, 100, 7);
        const ipv4_address UNREACHABLE_ADDRESS(TEST_NIC_UNREACHABLE_ADDRESS);
        const ipv4_address SILENT_ADDRESS(10, 0, 2, 99);

        constexpr milliseconds PING_TIMEOUT(2000);
        constexpr milliseconds UNRESOLVED_TIMEOUT(6000);
        constexpr size_t PING_PAYLOAD = 56;
        constexpr uint32_t BURST_PINGS = 200;
        constexpr uint32_t KERNEL_PINGED = 10;
        constexpr milliseconds SWAP_WAIT(10000);

        struct Session
        {
            CLISessionContext &context;
            uint32_t failures;

            bool Check(bool ok, const char *what)
            {
                if (!ok)
                {
                    minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                    context << minstd::format(buffer, "  FAIL: {}\n", what);
                    failures++;
                }

                return ok;
            }
        };

        int Request(uint32_t kind, uint32_t count, uint32_t length, TestNicReply &reply, uint32_t address = 0)
        {
            const TestNicRequest request = {kind, count, length, address};
            size_t reply_length = 0;

            const int result = GetChannel(ChannelId::TEST_NIC).Call(&request, sizeof(request), &reply, sizeof(reply), reply_length, CALL_TIMEOUT);

            if ((result == CHANNEL_SUCCESS) && ((reply_length != sizeof(reply)) || (reply.result != 0)))
            {
                return CHANNEL_TOO_LONG;
            }

            return result;
        }

        //  Until 'done' holds or the poll limit passes.

        template <typename Done>
        bool AwaitCondition(Done &&done, milliseconds timeout = milliseconds(POLL_MS * MAX_POLLS))
        {
            const int64_t deadline = NetworkNow() + timeout.count();

            while (NetworkNow() < deadline)
            {
                if (done())
                {
                    return true;
                }

                task::Task::GetTask().SleepFor(milliseconds(POLL_MS));
            }

            return done();
        }

        //  All zeros if there is no service to tell.

        NetworkInterface Nic()
        {
            return GetNetworkInterface(TEST_NIC_INTERFACE_NAME).value_or(NetworkInterface{});
        }

        bool AwaitLink(bool up, milliseconds timeout = milliseconds(POLL_MS * MAX_POLLS))
        {
            return AwaitCondition([up]()
                                  {
                                      const NetworkValue<NetworkInterface> nic = GetNetworkInterface(TEST_NIC_INTERFACE_NAME);

                                      return nic && ((nic->link_up != 0) == up); },
                                  timeout);
        }

        //  The driver's client: 0 for none, as the kernel sets it when a driver exits.

        uint32_t RingToken()
        {
            const uint8_t *data = GetChannel(ChannelId::TEST_NIC).Memory() + CHANNEL_DATA_OFFSET;

            return __atomic_load_n(reinterpret_cast<const uint32_t *>(data + PACKET_RING_STATUS_OFFSET + offsetof(PacketRingStatus, token)), __ATOMIC_ACQUIRE);
        }

        //  The driver serving the channel as a process other than 'previous', with the network service attached and the link up;
        //      its process id, or 0.

        uint32_t AwaitDriver(uint32_t previous)
        {
            uint32_t driver = 0;

            const bool attached = AwaitCondition([&]()
                                                 {
                                                     const DriverStatus status = GetDriverStatus(DriverId::TEST_NIC);

                                                     driver = status.process_id;

                                                     return (status.state == DriverState::RUNNING) && (driver != 0) && (driver != previous) &&
                                                            (GetChannel(ChannelId::TEST_NIC).Server() == driver) && (RingToken() != 0); });

            return (attached && AwaitLink(true)) ? driver : 0;
        }

        //  'count' frames from the driver, which the service takes and its stack has no use for.  With tnic0 not configured
        //      nothing else comes.

        bool TakesGenerated(Session &session, uint32_t count)
        {
            TestNicReply reply = {};
            const uint64_t before = Nic().frames_received;
            bool answered = true;

            return session.Check(Request(TEST_NIC_REQUEST_GENERATE, count, GENERATED_LENGTH, reply) == CHANNEL_SUCCESS, "the generate request failed") &&
                   session.Check(AwaitCondition(
                                     [&]()
                                     {
                                         const NetworkValue<NetworkInterface> nic = GetNetworkInterface(TEST_NIC_INTERFACE_NAME);

                                         answered = answered && nic;

                                         return nic && (nic->frames_received >= before + count);
                                     },
                                     BURST_TIMEOUT),
                                 "generated frames stopped arriving") &&
                   session.Check(answered, "the network service didn't answer while frames came") &&
                   session.Check(Nic().frames_received == before + count, "more frames arrived than were generated");
        }

        void CheckGenerated(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            if (TakesGenerated(session, GENERATED_FRAMES))
            {
                session.context << minstd::format(buffer, "  {} generated frames taken by the network service, which answered meanwhile\n", GENERATED_FRAMES);
            }
        }

        //  Kills the driver part way through a long burst: a new one has the service attached, with empty rings.

        void CheckKillMidBurst(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply = {};
            const uint32_t before = GetDriverStatus(DriverId::TEST_NIC).process_id;
            const uint64_t received = Nic().frames_received;

            if (!session.Check(Request(TEST_NIC_REQUEST_GENERATE, 1000000, 200, reply) == CHANNEL_SUCCESS, "the long generate request failed"))
            {
                return;
            }

            session.Check(AwaitCondition([&]()
                                         { return Nic().frames_received >= received + 500; }),
                          "the long burst didn't start");

            RestartDriver(DriverId::TEST_NIC);

            const uint32_t after = AwaitDriver(before);

            if (!session.Check(after != 0, "no new driver brought the link back up"))
            {
                return;
            }

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");
            session.Check(reply.frames_generated == 0, "the new driver kept generating");

            if (TakesGenerated(session, 100))
            {
                session.context << minstd::format(buffer, "  driver {} killed mid-burst; driver {} serves the rings\n", before, after);
            }
        }

        //  The network service has a driver that breaks the protocol restarted; its successor works.

        void CheckHostile(Session &session, uint32_t how, const char *label)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply = {};
            const uint32_t before = GetDriverStatus(DriverId::TEST_NIC).process_id;

            if (!session.Check(Request(TEST_NIC_REQUEST_BREAK_RING, how, 0, reply) == CHANNEL_SUCCESS, "the break request failed"))
            {
                return;
            }

            const uint32_t after = AwaitDriver(before);

            if (session.Check(after != 0, "the driver wasn't restarted after its protocol error") && TakesGenerated(session, 50))
            {
                session.context << minstd::format(buffer, "  {}: caught, driver {} replaced by {}\n", label, before, after);
            }
        }

        using Counter = network_stack::counter;

        //  The service's, since it started.

        uint64_t Count(Counter counter)
        {
            const NetworkValue<NetworkCounters> counters = GetNetworkCounters();
            const minstd::string_view name = network_stack::to_string(counter);

            for (size_t i = 0; counters && (i < counters->size()); i++)
            {
                if (name == minstd::string_view((*counters)[i].name))
                {
                    return (*counters)[i].value;
                }
            }

            return 0;
        }

        //  An address check's probes, its second announcement, and some slack.

        constexpr milliseconds ADDRESS_CHECK_TIME = address_claim::MAX_CHECK_TIME + address_claim::ANNOUNCE_INTERVAL + milliseconds(3000);

        //  An address was probed before it was used, then announced: both announcements are awaited, so the frames sent
        //      are the same however soon the next check begins.

        bool ProbedAndAnnounced(Session &session, uint64_t probes, uint64_t announcements)
        {
            (void)AwaitCondition([&]()
                                 { return Count(Counter::ARP_ANNOUNCEMENTS_SENT) >= announcements + address_claim::ANNOUNCE_NUM; },
                                 ADDRESS_CHECK_TIME);

            return session.Check(Count(Counter::ARP_PROBES_SENT) == probes + address_claim::PROBE_NUM, "the address wasn't probed three times") &&
                   session.Check(Count(Counter::ARP_ANNOUNCEMENTS_SENT) == announcements + address_claim::ANNOUNCE_NUM,
                                 "the address wasn't announced twice");
        }

        bool AddressIs(uint32_t state)
        {
            const NetworkValue<NetworkInterface> nic = GetNetworkInterface(TEST_NIC_INTERFACE_NAME);

            return nic && (nic->ipv4.state == state);
        }

        minstd::string_view Ended(NetworkResult result)
        {
            return (result == NetworkResult::SUCCESS) ? "replied" : ToString(result);
        }

        //  'count' pings to 'destination', each expected to end as 'expected'; how many did.

        uint32_t CheckPings(Session &session, const ip_address &destination, uint32_t count, NetworkResult expected, const char *label,
                            milliseconds timeout = PING_TIMEOUT, minstd::string_view zone = {})
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            uint32_t matched = 0;
            uint64_t round_trips_us = 0;

            for (uint32_t sequence = 1; sequence <= count; sequence++)
            {
                const PingOutcome result = Ping(destination, {.sequence_ = static_cast<uint16_t>(sequence), .payload_length_ = PING_PAYLOAD}, timeout, zone);

                if (result.result_ != expected)
                {
                    session.Check(false, "a ping ended differently");
                    session.context << minstd::format(buffer, "  {}: ping {} ended {}, not {}\n", label, sequence, Ended(result.result_), Ended(expected));
                    break;
                }

                matched++;
                round_trips_us += result.round_trip_us_;
            }

            if (matched == count)
            {
                session.context << minstd::format(buffer, "  {}: {} of {} {} ({} us average)\n", label, matched, count, Ended(expected),
                                                  round_trips_us / ((count > 0) ? count : 1));
            }

            return matched;
        }

        bool HasNeighbour(ipv4_address address, const mac_address &hardware)
        {
            const NetworkValue<NetworkNeighbours> neighbours = GetNeighbours(TEST_NIC_INTERFACE_NAME);

            for (size_t i = 0; neighbours && (i < neighbours->size()); i++)
            {
                const NetworkNeighbour &entry = (*neighbours)[i];

                if ((AddressFrom(entry.address) == ip_address(address)) && (entry.state == NETWORK_NEIGHBOUR_REACHABLE) && (mac_address(entry.mac) == hardware))
                {
                    return true;
                }
            }

            return false;
        }

        //  The static address, in use once it has been checked and announced.

        bool Configure(Session &session)
        {
            network_stack::configuration configuration;

            configuration.ip_address_ = KERNEL_ADDRESS;
            configuration.prefix_length_ = 24;
            configuration.gateway_ip_address_ = PEER_ADDRESS;

            const uint64_t probes = Count(Counter::ARP_PROBES_SENT);
            const uint64_t announcements = Count(Counter::ARP_ANNOUNCEMENTS_SENT);

            return session.Check(ConfigureNetworkInterface(TEST_NIC_INTERFACE_NAME, configuration) == NetworkResult::SUCCESS,
                                 "tnic0 could not be configured") &&
                   session.Check(AddressIs(NETWORK_ADDRESS_CHECKING), "tnic0's address was used before it was checked") &&
                   ProbedAndAnnounced(session, probes, announcements) &&
                   session.Check(AddressIs(NETWORK_ADDRESS_IN_USE), "tnic0's address isn't in use after its check");
        }

        //  The gateway's address: the test NIC answers the first probe for it as the gateway.

        void CheckStaticConflict(Session &session)
        {
            network_stack::configuration configuration;

            configuration.ip_address_ = PEER_ADDRESS;
            configuration.prefix_length_ = 24;

            const uint64_t probes = Count(Counter::ARP_PROBES_SENT);
            const uint64_t conflicts = Count(Counter::ADDRESS_CONFLICTS);

            if (!session.Check(ConfigureNetworkInterface(TEST_NIC_INTERFACE_NAME, configuration) == NetworkResult::SUCCESS,
                               "tnic0 could not be configured with the gateway's address"))
            {
                return;
            }

            session.Check(AwaitCondition([]()
                                         { return AddressIs(NETWORK_ADDRESS_CONFLICT); },
                                         ADDRESS_CHECK_TIME),
                          "the gateway's address wasn't found taken");
            session.Check((Count(Counter::ARP_PROBES_SENT) == probes + 1) && (Count(Counter::ADDRESS_CONFLICTS) == conflicts + 1),
                          "the conflict didn't come from the first probe");
            session.context << "  static address: the gateway's refused, another host answered its probe\n";
        }

        void CheckResolution(Session &session)
        {
            const uint64_t requests = Count(Counter::ARP_REQUESTS_SENT);

            CheckPings(session, PEER_ADDRESS, 5, NetworkResult::SUCCESS, "ping the gateway");
            session.Check(Count(Counter::ARP_REQUESTS_SENT) == requests + 1, "the gateway took more than one ARP request");
            session.Check(HasNeighbour(PEER_ADDRESS, PEER), "the gateway isn't in the ARP cache");

            CheckPings(session, REMOTE_ADDRESS, 3, NetworkResult::SUCCESS, "ping off-link, through the gateway");

            const PingOutcome unreachable = Ping(UNREACHABLE_ADDRESS, {.sequence_ = 1, .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);

            session.Check((unreachable.result_ == NetworkResult::UNREACHABLE) && (unreachable.error_type_ == icmp_message::DESTINATION_UNREACHABLE) &&
                              (unreachable.error_code_ == 1) && (unreachable.responder_ == PEER_ADDRESS),
                          "host unreachable from the gateway didn't end the ping");
            session.context << "  ping 192.0.2.1: host unreachable, from the gateway\n";

            const uint64_t failures = Count(Counter::ARP_FAILURES);

            CheckPings(session, SILENT_ADDRESS, 1, NetworkResult::UNRESOLVED, "ping a silent neighbour", UNRESOLVED_TIMEOUT);
            session.Check(Count(Counter::ARP_FAILURES) == failures + 1, "the failed resolution wasn't counted");
        }

        //  The first ARP request is lost; the retry gets through.

        void CheckArpRetry(Session &session)
        {
            TestNicReply reply = {};

            if (!session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed"))
            {
                return;
            }

            const uint32_t ignored = reply.frames_ignored;

            //  The discard must take the ARP request, so the address check's last frame has to reach the driver first.

            if (!Configure(session) ||
                !session.Check(AwaitCondition([&]()
                                              { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) &&
                                                       (reply.frames_ignored - ignored >= address_claim::PROBE_NUM + address_claim::ANNOUNCE_NUM); }),
                               "the address check's frames never reached the driver") ||
                !session.Check(Request(TEST_NIC_REQUEST_DISCARD, 1, 0, reply) == CHANNEL_SUCCESS, "the discard request failed"))
            {
                return;
            }

            const uint64_t requests = Count(Counter::ARP_REQUESTS_SENT);

            CheckPings(session, PEER_ADDRESS, 1, NetworkResult::SUCCESS, "ping after a lost ARP request", milliseconds(3000));
            session.Check(Count(Counter::ARP_REQUESTS_SENT) == requests + 2, "a lost ARP request wasn't retried once");
        }

        void CheckAnswersPings(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply = {};
            const uint64_t answered = Count(Counter::ICMP_ECHOES_ANSWERED);
            const uint64_t arp_replies = Count(Counter::ARP_REPLIES_SENT);

            if (!session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed"))
            {
                return;
            }

            const uint32_t before = reply.ping_replies;

            if (!session.Check(Request(TEST_NIC_REQUEST_PING, KERNEL_PINGED, 0, reply, KERNEL_ADDRESS.value()) == CHANNEL_SUCCESS,
                               "the ping request failed"))
            {
                return;
            }

            const bool all = AwaitCondition([&]()
                                            { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) &&
                                                     (reply.ping_replies == before + KERNEL_PINGED); });

            session.Check(all, "the kernel didn't answer every ping");
            session.Check(Count(Counter::ICMP_ECHOES_ANSWERED) == answered + KERNEL_PINGED, "the kernel's answers weren't counted");
            session.Check(Count(Counter::ARP_REPLIES_SENT) == arp_replies + 1, "the kernel didn't answer ARP once");
            session.context << minstd::format(buffer, "  pinged by the test NIC: {} of {} answered\n", reply.ping_replies - before, KERNEL_PINGED);
        }

        void CheckHostileFrames(Session &session)
        {
            TestNicReply reply = {};
            const uint64_t ip = Count(Counter::IP_MALFORMED);
            const uint64_t fragments = Count(Counter::IP_FRAGMENTS_DROPPED);
            const uint64_t icmp = Count(Counter::ICMP_MALFORMED);
            const uint64_t unknown = Count(Counter::IP_UNKNOWN_PROTOCOLS);
            const uint64_t arp = Count(Counter::ARP_MALFORMED);
            const uint64_t answered = Count(Counter::ICMP_ECHOES_ANSWERED);

            if (!session.Check(Request(TEST_NIC_REQUEST_SEND_HOSTILE, 0, 0, reply, KERNEL_ADDRESS.value()) == CHANNEL_SUCCESS,
                               "the hostile frames request failed"))
            {
                return;
            }

            session.Check(AwaitCondition([&]()
                                         { return Count(Counter::ARP_MALFORMED) == arp + TEST_NIC_HOSTILE_ARP_MALFORMED; }),
                          "the hostile frames didn't all arrive");
            session.Check(Count(Counter::IP_MALFORMED) == ip + TEST_NIC_HOSTILE_IP_MALFORMED, "malformed IP headers weren't all caught");
            session.Check(Count(Counter::IP_FRAGMENTS_DROPPED) == fragments + TEST_NIC_HOSTILE_FRAGMENTS, "the fragment wasn't dropped");
            session.Check(Count(Counter::ICMP_MALFORMED) == icmp + TEST_NIC_HOSTILE_ICMP_MALFORMED, "the bad ICMP checksum wasn't caught");
            session.Check(Count(Counter::IP_UNKNOWN_PROTOCOLS) == unknown + TEST_NIC_HOSTILE_UNKNOWN, "the unknown protocol wasn't counted");
            session.Check(Count(Counter::ICMP_ECHOES_ANSWERED) == answered, "a malformed echo request was answered");
            session.Check(AwaitCondition([&, refused = reply.protocol_unreachables]()
                                         { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) &&
                                                  (reply.protocol_unreachables == refused + TEST_NIC_HOSTILE_UNKNOWN); }),
                          "the unknown protocol wasn't answered with protocol unreachable");
            session.context << "  malformed IP, ICMP and ARP: each counted and ignored\n";

            CheckPings(session, PEER_ADDRESS, 3, NetworkResult::SUCCESS, "ping after the malformed frames");
        }

        //  The gateway redirects one off-link host to a second gateway: that host moves, and another stays.

        void CheckRedirect(Session &session)
        {
            const ipv4_address ANOTHER_REMOTE(198, 51, 100, 8);
            TestNicReply reply = {};
            const uint64_t accepted = Count(Counter::ICMP_REDIRECTS_ACCEPTED);

            if (!session.Check(Request(TEST_NIC_REQUEST_REDIRECT, 1, 0, reply) == CHANNEL_SUCCESS, "the redirect request failed"))
            {
                return;
            }

            const uint32_t via_router = reply.frames_via_router;

            CheckPings(session, REMOTE_ADDRESS, 1, NetworkResult::SUCCESS, "ping that drew a redirect");

            if (!session.Check(Count(Counter::ICMP_REDIRECTS_ACCEPTED) == accepted + 1, "the redirect wasn't taken"))
            {
                return;
            }

            const uint64_t requests = Count(Counter::ARP_REQUESTS_SENT);

            CheckPings(session, REMOTE_ADDRESS, 3, NetworkResult::SUCCESS, "ping through the redirected gateway");
            session.Check(Count(Counter::ARP_REQUESTS_SENT) == requests + 1, "the new gateway wasn't found with one ARP request");
            session.Check((Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) && (reply.frames_via_router == via_router + 3),
                          "the pings didn't go through the new gateway");

            CheckPings(session, ANOTHER_REMOTE, 1, NetworkResult::SUCCESS, "ping another host off-link");

            if (session.Check((Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) && (reply.frames_via_router == via_router + 3),
                              "a redirect moved a host it didn't name"))
            {
                session.context << "  redirect: that host moved to the second gateway, another stayed\n";
            }
        }

        //  A datagram to a port with no socket is answered, once the rate limit on ICMP errors allows another.

        void CheckClosedPort(Session &session)
        {
            constexpr uint32_t CLOSED_PORT = 4444;
            TestNicReply reply = {};

            task::Task::GetTask().SleepFor(network_stack::ICMP_ERROR_INTERVAL + milliseconds(POLL_MS));

            if (!session.Check(Request(TEST_NIC_REQUEST_SEND_UDP, 0, CLOSED_PORT, reply, KERNEL_ADDRESS.value()) == CHANNEL_SUCCESS,
                               "the UDP request failed"))
            {
                return;
            }

            const uint32_t refused = reply.port_unreachables;

            if (session.Check(AwaitCondition([&]()
                                             { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) &&
                                                      (reply.port_unreachables == refused + 1); }),
                              "a closed port wasn't answered with port unreachable"))
            {
                session.context << "  udp to a closed port: answered with port unreachable\n";
            }
        }

        //  Pings while the driver is swapped: the new one takes up the rings where they stand, so none is lost and the link never
        //      goes down.

        void CheckSwap(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const DriverStatus before = GetDriverStatus(DriverId::TEST_NIC);
            const uint64_t rechecks = Count(Counter::ADDRESS_RECHECKS);
            const int64_t deadline = NetworkNow() + SWAP_WAIT.count();
            DriverStatus after = before;
            uint32_t pings = 0;
            bool replied = session.Check(SwapDriver(DriverId::TEST_NIC), "the swap was refused");

            const auto ping = [&]()
            {
                pings++;
                replied = Ping(PEER_ADDRESS, {.sequence_ = static_cast<uint16_t>(pings), .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT).result_ == NetworkResult::SUCCESS;
            };

            while (replied && (after.swaps + after.failed_swaps == before.swaps + before.failed_swaps) && (NetworkNow() < deadline))
            {
                ping();
                after = GetDriverStatus(DriverId::TEST_NIC);
            }

            ping();

            if (session.Check(replied, "a ping was lost in a swap") &&
                session.Check((after.swaps == before.swaps + 1) && (after.process_id != before.process_id) && (after.kills == before.kills), "the driver wasn't swapped") &&
                session.Check((Nic().link_up != 0) && (Count(Counter::ADDRESS_RECHECKS) == rechecks), "the link went down in a swap"))
            {
                session.context << minstd::format(buffer, "  driver {} swapped for {}: {} pings answered meanwhile\n", before.process_id, after.process_id, pings);
            }
        }

        //  TCP to the peer's echo and discard services, through TcpStream and TcpExchange.

        constexpr milliseconds TCP_TIMEOUT(10000);
        constexpr size_t STREAM_BYTES = 65536;
        constexpr uint32_t ZERO_WINDOW_MS = 1000;
        const tcp_endpoint TCP_ECHO = {.ip_address_ = PEER_ADDRESS, .port_ = tcp_port(TEST_NIC_TCP_ECHO_PORT)};
        const tcp_endpoint TCP_DISCARD = {.ip_address_ = PEER_ADDRESS, .port_ = tcp_port(TEST_NIC_TCP_DISCARD_PORT)};
        const tcp_endpoint TCP_CLOSED = {.ip_address_ = PEER_ADDRESS, .port_ = tcp_port(4242)};
        constexpr uint8_t TCP_CLOSED_DATA[10] = {};

        uint8_t Pattern(size_t index)
        {
            return static_cast<uint8_t>((index * 31) + (index >> 8));
        }

        TcpReply Patterned(size_t length)
        {
            TcpReply bytes;

            for (size_t index = 0; index < length; index++)
            {
                bytes.append(Pattern(index));
            }

            return bytes;
        }

        bool Echoed(const TcpReplyResult &reply, byte_view request)
        {
            return reply && equal_bytes((*reply)->view(), request);
        }

        bool PeerCounters(Session &session, TestNicReply &reply)
        {
            return session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");
        }

        //  The link comes back up: the address is out of use until ARP has checked it again.

        void CheckRestartWhileConfigured(Session &session)
        {
            const uint32_t before = GetDriverStatus(DriverId::TEST_NIC).process_id;
            const uint64_t rechecks = Count(Counter::ADDRESS_RECHECKS);
            const uint64_t probes = Count(Counter::ARP_PROBES_SENT);
            const uint64_t announcements = Count(Counter::ARP_ANNOUNCEMENTS_SENT);
            TcpStream::ConnectResult stream = TcpStream::Connect(TCP_DISCARD, TCP_TIMEOUT);

            session.Check(stream.has_value(), "no TCP connection to the discard service");

            RestartDriver(DriverId::TEST_NIC);

            if (!session.Check(AwaitDriver(before) != 0, "no new driver brought the link back up") ||
                !session.Check(AwaitCondition([&]()
                                              { return Count(Counter::ADDRESS_RECHECKS) == rechecks + 1; }),
                               "the address wasn't taken out of use when the link came up") ||
                !ProbedAndAnnounced(session, probes, announcements) ||
                !session.Check(AddressIs(NETWORK_ADDRESS_IN_USE), "tnic0's address isn't back in use"))
            {
                return;
            }

            session.context << "  link up again: the address checked by ARP before use\n";
            CheckPings(session, PEER_ADDRESS, 3, NetworkResult::SUCCESS, "ping after a driver restart");

            const TcpReply request = Patterned(100);

            if (stream && session.Check(stream->Receive(milliseconds(0)).result_code() == NetworkResult::ADDRESS_LOST, "a connection outlived its address") &&
                session.Check(Echoed(TcpExchange(TCP_ECHO, request.view(), TCP_TIMEOUT, __os_dynamic_heap_resource), request.view()), "no TCP echo after a driver restart"))
            {
                session.context << "  tcp: the restart ended the open connection, and a new one echoed\n";
            }
        }

        //  The IPv4 stack over the test NIC, then the interface handed back.

        void CheckBlast(Session &session);
        void CheckTcp(Session &session);

        void CheckStack(Session &session)
        {
            CheckStaticConflict(session);

            if (!Configure(session))
            {
                return;
            }

            session.context << "  static address: probed by ARP before use, then announced\n";

            CheckResolution(session);
            CheckArpRetry(session);
            CheckAnswersPings(session);
            CheckHostileFrames(session);
            CheckClosedPort(session);
            CheckRedirect(session);
            CheckSwap(session);
            CheckPings(session, PEER_ADDRESS, BURST_PINGS, NetworkResult::SUCCESS, "ping burst");
            CheckBlast(session);
            CheckTcp(session);
            CheckRestartWhileConfigured(session);

            session.Check(DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "tnic0 could not be deconfigured");
            session.Check(Nic().ipv4_mode == NETWORK_OFF, "tnic0 stayed configured");
            session.Check(Ping(PEER_ADDRESS, {.sequence_ = 1, .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT).result_ == NetworkResult::NO_ROUTE,
                          "a ping found a route with nothing configured");
        }

        //  DHCP, DNS and UDP, through the test NIC's servers at the peer.

        constexpr uint32_t LEASE_SECONDS = 30;              //  so the renewal comes 15 s after the ACK, after the DNS and UDP checks
        constexpr milliseconds LEASE_WAIT(30000);           //  a lost DISCOVER's retry, or the next renewal, and the address check
        constexpr milliseconds RESOLVE_TIMEOUT(8000);
        constexpr milliseconds SILENT_PORT_TIMEOUT(300);
        constexpr uint32_t UDP_ECHOES = 20;
        constexpr minimaltcpip::udp_port SILENT_PORT(9);
        const ipv4_address LEASE_ADDRESS(TEST_NIC_LEASE_ADDRESS);

        NetworkDhcp DhcpNow()
        {
            return GetDhcpStatus(TEST_NIC_INTERFACE_NAME).value_or(NetworkDhcp{});
        }

        //  Until 'done' holds of the DHCP client, or 'timeout' passes.

        template <typename Done>
        bool AwaitDhcp(Done &&done, milliseconds timeout)
        {
            return AwaitCondition([&]()
                                  { return done(DhcpNow()); },
                                  timeout);
        }

        bool Bound(const NetworkDhcp &status)
        {
            return status.state == NETWORK_DHCP_BOUND;
        }

        bool ConfiguredByLease(Session &session)
        {
            const NetworkInterface nic = Nic();

            return session.Check((nic.ipv4.state == NETWORK_ADDRESS_IN_USE) && (Ipv4From(nic.ipv4.bytes) == LEASE_ADDRESS) && (nic.ipv4.prefix_length == 24) &&
                                     (Ipv4From(nic.gateway) == PEER_ADDRESS) && (Ipv4From(nic.dns_server) == PEER_ADDRESS),
                                 "the interface's configuration isn't the lease's");
        }

        //  The first DISCOVER is lost; the retry gets the lease.

        bool CheckLease(Session &session, NetworkDhcp &leased)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply = {};
            const uint64_t probes = Count(Counter::ARP_PROBES_SENT);
            const uint64_t announcements = Count(Counter::ARP_ANNOUNCEMENTS_SENT);

            if (!session.Check(Request(TEST_NIC_REQUEST_SET_LEASE, LEASE_SECONDS, 0, reply) == CHANNEL_SUCCESS, "the lease request failed") ||
                !session.Check(Request(TEST_NIC_REQUEST_DISCARD, 1, 0, reply) == CHANNEL_SUCCESS, "the discard request failed") ||
                !session.Check(StartDhcp(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "DHCP didn't start on tnic0"))
            {
                return false;
            }

            if (!session.Check(AwaitDhcp(Bound, LEASE_WAIT), "no lease within 30 s"))
            {
                return false;
            }

            const NetworkDhcp status = DhcpNow();

            leased = status;
            session.Check(status.discovers == 2, "the lost DISCOVER wasn't sent again, once");
            session.Check(status.lease_seconds == LEASE_SECONDS, "the lease isn't the server's length");

            if (ConfiguredByLease(session))
            {
                session.context << minstd::format(buffer, "  dhcp: {}/24 leased after a lost DISCOVER, gateway and DNS {}\n",
                                                  Ipv4From(status.address).to_string(), Ipv4From(status.gateway).to_string());
            }

            if (ProbedAndAnnounced(session, probes, announcements))
            {
                session.context << "  dhcp: the address probed by ARP before use, then announced\n";
            }

            return true;
        }

        void CheckDns(Session &session)
        {
            TestNicReply reply = {};

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");

            const uint32_t answered = reply.dns_answered;
            const LookupOutcome first = Resolve(TEST_NIC_DNS_NAME, RESOLVE_TIMEOUT);
            const LookupOutcome second = Resolve("PEER.tnic.", RESOLVE_TIMEOUT);

            session.Check((first.ipv4() == PEER_ADDRESS) && (first.queries_ == 1),
                          "peer.tnic didn't resolve to the peer with one query");
            session.Check((second.ipv4() == PEER_ADDRESS) && (second.queries_ == 0),
                          "the second lookup, in other case and with a trailing dot, didn't come from the cache");
            session.Check((Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) && (reply.dns_answered == answered + 1),
                          "the cached lookup reached the server");
            session.context << "  nslookup peer.tnic: 10.0.2.2, then from the cache\n";

            const LookupOutcome missing = Resolve("nowhere.tnic", RESOLVE_TIMEOUT);

            session.Check((missing.result_ == NetworkResult::NOT_FOUND) && (missing.queries_ == 1), "nowhere.tnic wasn't a name error");
            session.Check(Request(TEST_NIC_REQUEST_DISCARD, 1, 0, reply) == CHANNEL_SUCCESS, "the discard request failed");

            const LookupOutcome retried = Resolve("lost.tnic", RESOLVE_TIMEOUT);
            const LookupOutcome malformed = Resolve("bad..name", RESOLVE_TIMEOUT);

            session.Check((retried.result_ == NetworkResult::NOT_FOUND) && (retried.queries_ == 2), "a lost query wasn't sent again, once");
            session.Check(malformed.result_ == NetworkResult::BAD_ADDRESS, "a malformed name was looked up");
            session.context << "  nslookup nowhere.tnic: not found; a lost query sent again; a bad name refused\n";

            const LookupOutcome by_name = Resolve(TEST_NIC_DNS_NAME, RESOLVE_TIMEOUT);

            if (session.Check(by_name.ipv4().has_value(), "peer.tnic stopped resolving"))
            {
                CheckPings(session, *by_name.ipv4(), 3, NetworkResult::SUCCESS, "ping peer.tnic");
            }
        }

        //  Datagrams of every size from empty to the largest, each echoed intact; one to a port nobody answers.

        void CheckUdpEcho(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            uint32_t intact = 0;

            for (uint32_t i = 0; i < UDP_ECHOES; i++)
            {
                const size_t length = (i * 79) % (network_stack::MAX_UDP_PAYLOAD + 1);
                UdpPayload datagram;

                for (size_t k = 0; k < length; k++)
                {
                    datagram.append(static_cast<uint8_t>(i * 3 + k));
                }

                const NetworkValue<UdpPayload> reply = UdpExchange(PEER_ADDRESS, minimaltcpip::udp_port(TEST_NIC_ECHO_PORT), datagram.view(), PING_TIMEOUT);

                if (!session.Check(reply && equal_bytes(reply->view(), datagram.view()), "a UDP echo didn't come back intact"))
                {
                    session.context << minstd::format(buffer, "  udp echo {} of {} bytes: {}, {} bytes back\n", i, length, ToString(reply.result_code()),
                                                      reply ? reply->length() : 0);
                    return;
                }

                intact++;
            }

            UdpPayload datagram;

            datagram.append_zeros(8);

            session.Check(UdpExchange(PEER_ADDRESS, SILENT_PORT, datagram.view(), SILENT_PORT_TIMEOUT).result_code() == NetworkResult::TIMED_OUT,
                          "a port nobody serves answered");
            session.context << minstd::format(buffer, "  udp echo: {} of {} datagrams back intact; a silent port timed out\n", intact, UDP_ECHOES);
        }

        //  An echo that comes back in two fragments, the last first.

        void CheckFragments(Session &session)
        {
            constexpr size_t LENGTH = 600;
            TestNicReply reply = {};
            UdpPayload datagram;

            for (size_t i = 0; i < LENGTH; i++)
            {
                datagram.append(static_cast<uint8_t>(i * 5 + 1));
            }

            const uint64_t reassembled = Count(Counter::IP_REASSEMBLED);

            if (!session.Check(Request(TEST_NIC_REQUEST_FRAGMENT, 1, 0, reply) == CHANNEL_SUCCESS, "the fragment request failed"))
            {
                return;
            }

            const NetworkValue<UdpPayload> echoed = UdpExchange(PEER_ADDRESS, minimaltcpip::udp_port(TEST_NIC_ECHO_PORT), datagram.view(), PING_TIMEOUT);

            if (session.Check(echoed && equal_bytes(echoed->view(), datagram.view()) && (Count(Counter::IP_REASSEMBLED) == reassembled + 1),
                              "a fragmented datagram didn't come back whole"))
            {
                session.context << "  udp echo in two fragments, the last first: reassembled intact\n";
            }
        }

        //  The server says nobody serves the port: a UDP exchange and a lookup each end there, without waiting.

        void CheckRefused(Session &session)
        {
            TestNicReply reply = {};
            UdpPayload datagram;

            datagram.append_zeros(8);

            session.Check((Request(TEST_NIC_REQUEST_REFUSE, 1, 0, reply) == CHANNEL_SUCCESS) &&
                              (UdpExchange(PEER_ADDRESS, minimaltcpip::udp_port(TEST_NIC_ECHO_PORT), datagram.view(), RESOLVE_TIMEOUT).result_code() == NetworkResult::UNREACHABLE),
                          "port unreachable didn't end a UDP exchange");

            session.Check(Request(TEST_NIC_REQUEST_REFUSE, 1, 0, reply) == CHANNEL_SUCCESS, "the refuse request failed");

            const LookupOutcome refused = Resolve("refused.tnic", RESOLVE_TIMEOUT);

            if (session.Check((refused.result_ == NetworkResult::UNREACHABLE) && (refused.queries_ == 1),
                              "port unreachable didn't end a lookup after one query"))
            {
                session.context << "  port unreachable: ended a udp exchange and a lookup at once\n";
            }
        }

        //  A second of datagrams to a port the peer ignores: each one the interface took reaches the driver, and the
        //      interface counts every frame and byte.

        constexpr milliseconds BLAST_TIME(1000);
        constexpr size_t BLAST_PAYLOAD = 1472;
        constexpr size_t BLAST_FRAME = 1514;
        constexpr milliseconds BLAST_DRAIN(2000);

        void CheckBlast(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply;

            if (!session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed"))
            {
                return;
            }

            const uint32_t ignored = reply.frames_ignored;
            const NetworkInterface before = Nic();
            const UdpBlastResult result = UdpBlast(PEER_ADDRESS, SILENT_PORT, BLAST_PAYLOAD, BLAST_TIME);

            if (!session.Check((result.result_ == NetworkResult::SUCCESS) && (result.datagrams_ > 0), "the blast sent nothing"))
            {
                return;
            }

            const NetworkInterface after = Nic();

            session.Check(AwaitCondition([&]()
                                         { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) &&
                                                  (reply.frames_ignored - ignored == result.datagrams_); },
                                         BLAST_DRAIN),
                          "the driver didn't get every datagram the interface took");
            session.Check(after.frames_sent - before.frames_sent >= result.datagrams_, "the interface didn't count every frame sent");
            session.Check(after.bytes_sent - before.bytes_sent >= result.datagrams_ * BLAST_FRAME, "the interface didn't count every byte sent");
            session.context << minstd::format(buffer, "  blast: {} datagrams in {} ms, the ring full {} time(s), all reached the driver\n",
                                              result.datagrams_, result.elapsed_us_ / 1000, result.full_waits_);
        }

        void CheckTcpEchoes(Session &session)
        {
            constexpr size_t LENGTHS[] = {1, 100, 1460, 1461, 3000, TCP_EXCHANGE_REPLY};

            for (const size_t length : LENGTHS)
            {
                const TcpReply request = Patterned(length);

                if (!session.Check(Echoed(TcpExchange(TCP_ECHO, request.view(), TCP_TIMEOUT, __os_dynamic_heap_resource), request.view()), "a TCP echo didn't come back intact"))
                {
                    return;
                }
            }

            session.context << "  tcp: echoes of 1 to 4096 bytes came back intact, each connection closed\n";
        }

        //  More than the peer's window, so the stream must read while it sends.

        void CheckTcpStream(Session &session)
        {
            TcpStream::ConnectResult stream = TcpStream::Connect(TCP_ECHO, TCP_TIMEOUT);

            if (!session.Check(stream.has_value(), "no TCP connection to the echo service"))
            {
                return;
            }

            const TcpReply block = Patterned(TCP_EXCHANGE_REPLY);
            const int64_t start = NetworkNow();
            size_t sent = 0;
            size_t received = 0;
            bool intact = true;
            bool ended = false;

            while (!ended && intact && (NetworkNow() - start < TCP_TIMEOUT.count()))
            {
                if (sent < STREAM_BYTES)
                {
                    const size_t offset = sent % TCP_EXCHANGE_REPLY;
                    const TcpStream::SendResult queued = stream->Send(block.view().subview(offset, minstd::min(TCP_EXCHANGE_REPLY - offset, STREAM_BYTES - sent)), milliseconds(10));

                    sent += queued.value_or(0);

                    if ((sent == STREAM_BYTES) && !session.Check(stream->Shutdown() == NetworkResult::SUCCESS, "the stream couldn't be shut down"))
                    {
                        return;
                    }
                }

                const TcpStream::ReceiveResult read = stream->Receive(milliseconds((sent < STREAM_BYTES) ? 0 : 100));

                if (read)
                {
                    for (size_t index = 0; intact && (index < read->length()); index++)
                    {
                        intact = ((*read)[index] == Pattern((received + index) % TCP_EXCHANGE_REPLY));
                    }

                    received += read->length();
                }
                else if (read.result_code() != NetworkResult::WOULD_BLOCK)
                {
                    ended = (read.result_code() == NetworkResult::ENDED);

                    if (!session.Check(ended, "the stream ended badly"))
                    {
                        return;
                    }
                }
            }

            if (session.Check(intact, "the stream's echo wasn't what was sent") && session.Check(ended && (received == STREAM_BYTES), "the stream's echo stopped short") &&
                session.Check(stream->AwaitClose(TCP_TIMEOUT) == NetworkResult::SUCCESS, "the stream didn't close"))
            {
                minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                session.context << minstd::format(buffer, "  tcp: {} bytes echoed through a stream, in order, in {} ms\n", received, NetworkNow() - start);
            }
        }

        void CheckTcpRefused(Session &session)
        {
            const uint64_t failures = Count(Counter::TCP_CONNECT_FAILURES);
            const TcpStream::ConnectResult refused = TcpStream::Connect(TCP_CLOSED, TCP_TIMEOUT);

            if (session.Check(!refused && (refused.result_code() == NetworkResult::REFUSED), "a closed port's RST didn't refuse the connection") &&
                session.Check(Count(Counter::TCP_CONNECT_FAILURES) == failures + 1, "the refused connection wasn't counted"))
            {
                session.context << "  tcp: a closed port refused the connection\n";
            }
        }

        void CheckTcpDropped(Session &session)
        {
            TestNicReply reply;

            if (!PeerCounters(session, reply))
            {
                return;
            }

            const uint32_t dropped = reply.tcp_dropped;
            const uint64_t retransmitted = Count(Counter::TCP_RETRANSMITTED) + Count(Counter::TCP_FAST_RETRANSMITS);
            const TcpReply request = Patterned(3000);

            if (session.Check(Request(TEST_NIC_REQUEST_TCP_DROP, 1, 0, reply) == CHANNEL_SUCCESS, "the TCP drop request failed") &&
                session.Check(Echoed(TcpExchange(TCP_ECHO, request.view(), TCP_TIMEOUT, __os_dynamic_heap_resource), request.view()), "the echo with a segment dropped didn't come back intact") &&
                PeerCounters(session, reply) && session.Check(reply.tcp_dropped == dropped + 1, "the peer didn't drop a segment") &&
                session.Check(Count(Counter::TCP_RETRANSMITTED) + Count(Counter::TCP_FAST_RETRANSMITS) > retransmitted, "the dropped segment wasn't sent again"))
            {
                session.context << "  tcp: a dropped segment was sent again, the echo intact\n";
            }
        }

        //  The peer offers no window for a while: what is sent waits, probing it, and goes once it opens.

        void CheckTcpZeroWindow(Session &session)
        {
            TestNicReply reply;
            TcpStream::ConnectResult stream = TcpStream::Connect(TCP_DISCARD, TCP_TIMEOUT);

            if (!session.Check(stream.has_value(), "no TCP connection to the discard service") || !PeerCounters(session, reply))
            {
                return;
            }

            const uint32_t before = reply.tcp_bytes_received;
            const uint64_t segments = Count(Counter::TCP_RECEIVED);
            const TcpReply data = Patterned(TCP_EXCHANGE_REPLY);
            const int64_t start = NetworkNow();

            //  Sent before the stack has the peer's ACK closing its window, the data would be dropped and wait for a
            //      retransmission, not a window update.

            if (!session.Check(Request(TEST_NIC_REQUEST_TCP_ZERO_WINDOW, ZERO_WINDOW_MS, 0, reply) == CHANNEL_SUCCESS, "the zero window request failed") ||
                !session.Check(AwaitCondition([&]()
                                              { return Count(Counter::TCP_RECEIVED) > segments; }),
                               "the peer didn't close its window") ||
                !session.Check(stream->Send(data.view(), TCP_TIMEOUT).value_or(0) == data.length(), "the data wasn't queued") ||
                !session.Check(stream->Shutdown() == NetworkResult::SUCCESS, "the connection couldn't be shut down") ||
                !session.Check(stream->Receive(TCP_TIMEOUT).result_code() == NetworkResult::ENDED, "the discard service didn't finish") ||
                !session.Check(stream->AwaitClose(TCP_TIMEOUT) == NetworkResult::SUCCESS, "the connection didn't close"))
            {
                return;
            }

            const int64_t elapsed = NetworkNow() - start;

            if (PeerCounters(session, reply) && session.Check(reply.tcp_bytes_received == before + data.length(), "the peer didn't get all the data") &&
                session.Check((elapsed >= ZERO_WINDOW_MS - 100) && (elapsed < 2 * ZERO_WINDOW_MS), "the data didn't go when the window opened"))
            {
                minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                session.context << minstd::format(buffer, "  tcp: data held by a zero window went when it opened, after {} ms\n", elapsed);
            }
        }

        void CheckTcpReset(Session &session)
        {
            TestNicReply reply;
            TcpStream::ConnectResult stream = TcpStream::Connect(TCP_DISCARD, TCP_TIMEOUT);

            if (!session.Check(stream.has_value(), "no TCP connection to the discard service") ||
                !session.Check(Request(TEST_NIC_REQUEST_TCP_RESET, 0, 0, reply) == CHANNEL_SUCCESS, "the TCP reset request failed"))
            {
                return;
            }

            if (session.Check(stream->Receive(TCP_TIMEOUT).result_code() == NetworkResult::RESET, "the peer's RST didn't end the connection") &&
                session.Check(stream->Send(TCP_CLOSED_DATA, TCP_TIMEOUT).result_code() == NetworkResult::RESET, "a reset connection took data"))
            {
                session.context << "  tcp: the peer's RST ended the connection\n";
            }
        }

        //  A second of TCP to the discard service: what the blast counts as acknowledged is what the peer received.

        void CheckTcpBlast(Session &session)
        {
            TestNicReply reply;

            if (!PeerCounters(session, reply))
            {
                return;
            }

            const uint32_t before = reply.tcp_bytes_received;
            const TcpTransferResult result = TcpBlast(TCP_DISCARD, BLAST_TIME);

            if (session.Check((result.result_ == NetworkResult::SUCCESS) && (result.connections_ == 1) && (result.bytes_ > 0), "the TCP blast failed") &&
                PeerCounters(session, reply) && session.Check(reply.tcp_bytes_received - before == result.bytes_, "the peer didn't get what the blast counted"))
            {
                minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                session.context << minstd::format(buffer, "  tcp blast: {} bytes in {} ms, all acknowledged\n", result.bytes_, result.elapsed_us_ / 1000);
            }
        }

        void CheckTcp(Session &session)
        {
            CheckTcpEchoes(session);
            CheckTcpStream(session);
            CheckTcpBlast(session);
            CheckTcpRefused(session);
            CheckTcpDropped(session);
            CheckTcpZeroWindow(session);
            CheckTcpReset(session);
        }

        //  The first renewal, counted from the lease, so a slow run of the checks before can't make this wait for a second.

        void CheckRenewal(Session &session, uint32_t renewals)
        {
            if (session.Check(AwaitDhcp([&](const NetworkDhcp &status)
                                        { return Bound(status) && (status.renewals > renewals); },
                                        LEASE_WAIT),
                              "the lease wasn't renewed") &&
                ConfiguredByLease(session))
            {
                session.context << "  dhcp: the lease renewed, its address kept\n";
            }
        }

        //  A NAK to the renewal loses the lease; the client starts again and gets a new one.

        void CheckNak(Session &session)
        {
            TestNicReply reply = {};
            const NetworkDhcp before = DhcpNow();
            const uint64_t probes = Count(Counter::ARP_PROBES_SENT);
            const uint64_t announcements = Count(Counter::ARP_ANNOUNCEMENTS_SENT);

            if (!session.Check(Request(TEST_NIC_REQUEST_NAK, 1, 0, reply) == CHANNEL_SUCCESS, "the NAK request failed"))
            {
                return;
            }

            const bool leased_again = AwaitDhcp(
                [&](const NetworkDhcp &status)
                { return Bound(status) && (status.losses > before.losses) && (status.leases > before.leases); },
                LEASE_WAIT);

            if (session.Check(leased_again, "a NAK didn't end the lease, or no new lease followed") && ConfiguredByLease(session))
            {
                session.Check(DhcpNow().naks == before.naks + 1, "the NAK wasn't counted");
                ProbedAndAnnounced(session, probes, announcements);
                session.context << "  dhcp: a NAK at renewal lost the lease, and a new one followed\n";
                CheckPings(session, PEER_ADDRESS, 3, NetworkResult::SUCCESS, "ping over the new lease");
            }
        }

        //  The driver restarts under the lease: once the link is up again the lease is confirmed with the server
        //      (INIT-REBOOT), then its address checked before it is used again.

        void CheckReboot(Session &session)
        {
            const uint32_t before = GetDriverStatus(DriverId::TEST_NIC).process_id;
            const NetworkDhcp leased = DhcpNow();
            const uint64_t rechecks = Count(Counter::ADDRESS_RECHECKS);
            const uint64_t probes = Count(Counter::ARP_PROBES_SENT);
            const uint64_t announcements = Count(Counter::ARP_ANNOUNCEMENTS_SENT);

            RestartDriver(DriverId::TEST_NIC);

            if (!session.Check(AwaitDriver(before) != 0, "no new driver brought the link back up") ||
                !session.Check(AwaitDhcp([&](const NetworkDhcp &status)
                                         { return Bound(status) && (status.acks > leased.acks); },
                                         LEASE_WAIT),
                               "the lease wasn't confirmed after the link came up") ||
                !ProbedAndAnnounced(session, probes, announcements) || !ConfiguredByLease(session))
            {
                return;
            }

            const NetworkDhcp confirmed = DhcpNow();

            session.Check(Count(Counter::ADDRESS_RECHECKS) == rechecks + 1, "the address wasn't taken out of use when the link came up");
            session.Check((confirmed.requests == leased.requests + 1) &&
                              (confirmed.leases == leased.leases) &&
                              (confirmed.losses == leased.losses),
                          "the lease wasn't kept through one INIT-REBOOT request");
            session.context << "  dhcp: link up again, the lease confirmed by INIT-REBOOT, then its address checked\n";
            CheckPings(session, PEER_ADDRESS, 3, NetworkResult::SUCCESS, "ping after the link came back");
        }

        //  The link coming back empties the ARP cache, so the RELEASE has to find its server first.

        bool ForgetServer(Session &session)
        {
            TestNicReply reply = {};
            const NetworkDhcp leased = DhcpNow();
            const uint64_t probes = Count(Counter::ARP_PROBES_SENT);
            const uint64_t announcements = Count(Counter::ARP_ANNOUNCEMENTS_SENT);

            return session.Check(Request(TEST_NIC_REQUEST_SET_LINK, 0, 0, reply) == CHANNEL_SUCCESS, "the link-down request failed") &&
                   session.Check(AwaitLink(false), "the link didn't go down") &&
                   session.Check(Request(TEST_NIC_REQUEST_SET_LINK, 1, 0, reply) == CHANNEL_SUCCESS, "the link-up request failed") &&
                   session.Check(AwaitLink(true), "the link didn't come back up") &&
                   session.Check(AwaitDhcp([&](const NetworkDhcp &status)
                                           { return Bound(status) && (status.acks > leased.acks); },
                                           LEASE_WAIT),
                                 "the lease wasn't confirmed after the link came up") &&
                   ProbedAndAnnounced(session, probes, announcements) &&
                   session.Check(!HasNeighbour(PEER_ADDRESS, PEER), "the server was still in the ARP cache");
        }

        void CheckRelease(Session &session)
        {
            TestNicReply reply = {};

            if (!ForgetServer(session))
            {
                return;
            }

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");

            const uint32_t releases = reply.dhcp_releases;
            const uint64_t requests = Count(Counter::ARP_REQUESTS_SENT);

            session.Check(DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "tnic0 could not be deconfigured");
            session.Check(Count(Counter::ARP_REQUESTS_SENT) == requests + 1, "the server wasn't found with one ARP request");

            if (session.Check(AwaitCondition([&]()
                                             { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) &&
                                                      (reply.dhcp_releases == releases + 1); }),
                              "the lease wasn't released"))
            {
                session.context << "  dhcp: the lease released on deconfiguring, its server found by ARP first\n";
            }

            const LookupOutcome cached = Resolve(TEST_NIC_DNS_NAME, RESOLVE_TIMEOUT);
            const LookupOutcome unknown = Resolve("nowhere.tnic", RESOLVE_TIMEOUT);

            session.Check(cached.result_ == NetworkResult::NO_SERVER, "a cached name resolved with nothing configured");
            session.Check(unknown.result_ == NetworkResult::NO_SERVER, "a lookup found a DNS server with nothing configured");
        }

        void CheckAddressing(Session &session)
        {
            NetworkDhcp leased = {};

            if (!CheckLease(session, leased))
            {
                DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME);
                return;
            }

            CheckPings(session, PEER_ADDRESS, 3, NetworkResult::SUCCESS, "ping over the lease");
            CheckDns(session);
            CheckUdpEcho(session);
            CheckFragments(session);
            CheckRefused(session);
            CheckRenewal(session, leased.renewals);
            CheckNak(session);
            CheckReboot(session);
            CheckRelease(session);
        }

        //  IPv6, with the test NIC as host and router.  It runs last, and prints what it added to the counters that the
        //      QEMU regression checks exactly, since its timers make them vary: TCP's segments left out, which that
        //      counts already.

        ipv6_address Ipv6(uint64_t prefix, uint64_t identifier)
        {
            byte_buffer<ipv6_address::LENGTH> bytes;

            bytes.append_be32(static_cast<uint32_t>(prefix >> 32));
            bytes.append_be32(static_cast<uint32_t>(prefix));
            bytes.append_be32(static_cast<uint32_t>(identifier >> 32));
            bytes.append_be32(static_cast<uint32_t>(identifier));

            return ipv6_address(bytes.view());
        }

        constexpr uint64_t LINK_LOCAL_PREFIX = 0xFE80000000000000ULL;
        constexpr uint32_t LEASE6_SECONDS = 12;             //  so the renewal comes 6 s after the lease
        constexpr milliseconds IPV6_WAIT(15000);            //  a solicitation's delay, address checks, and DHCPv6's first delay
        constexpr milliseconds DHCPV6_WAIT(20000);

        const ipv6_address PEER6 = Ipv6(TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_PEER);
        const ipv6_address PEER6_LINK_LOCAL = Ipv6(LINK_LOCAL_PREFIX, TEST_NIC_IPV6_PEER_LINK_LOCAL);
        const ipv6_address LEASE6 = Ipv6(TEST_NIC_IPV6_PREFIX, TEST_NIC_IPV6_LEASE);
        const ipv6_address REMOTE6 = Ipv6(0x20010DB800010000ULL, 7);
        const ipv6_address UNREACHABLE6 = Ipv6(TEST_NIC_IPV6_UNREACHABLE_PREFIX, 1);

        int Request6(uint32_t kind, uint32_t count, const ipv6_address &address, TestNicReply &reply)
        {
            TestNicRequest request = {};
            size_t reply_length = 0;

            request.kind = kind;
            request.count = count;

            for (size_t i = 0; i < ipv6_address::LENGTH; i++)
            {
                request.address6[i] = address.bytes()[i];
            }

            const int result = GetChannel(ChannelId::TEST_NIC).Call(&request, sizeof(request), &reply, sizeof(reply), reply_length, CALL_TIMEOUT);

            if ((result == CHANNEL_SUCCESS) && ((reply_length != sizeof(reply)) || (reply.result != 0)))
            {
                return CHANNEL_TOO_LONG;
            }

            return result;
        }

        //  The address of 'source' in use, if there is one.

        minstd::optional<ipv6_address> InUse(const NetworkIpv6Status &status, uint32_t source)
        {
            for (uint32_t i = 0; i < status.address_count; i++)
            {
                const NetworkIpv6Address &address = status.addresses[i];

                if ((address.source == source) && (address.state == NETWORK_ADDRESS_IN_USE) && (address.deprecated == 0))
                {
                    return Ipv6From(address.bytes);
                }
            }

            return minstd::nullopt;
        }

        template <typename Done>
        bool AwaitIpv6(Done &&done, milliseconds timeout)
        {
            return AwaitCondition([&]()
                                  {
                                      const NetworkValue<NetworkIpv6Status> status = GetIpv6Status(TEST_NIC_INTERFACE_NAME);

                                      return status && done(*status); },
                                  timeout);
        }

        //  Until the test NIC's counters satisfy 'done'.

        template <typename Done>
        bool AwaitPeer(Done &&done)
        {
            TestNicReply reply = {};

            return AwaitCondition([&]()
                                  { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) && done(reply); });
        }

        //  A link-local address, then one from the advertised prefix, each checked before use.

        bool CheckSlaac(Session &session, ipv6_address &slaac)
        {
            if (!session.Check(StartIpv6(TEST_NIC_INTERFACE_NAME, {}) == NetworkResult::SUCCESS, "IPv6 could not be started"))
            {
                return false;
            }

            //  The two are checked at once, as a router is solicited before the link-local address is in use.

            const bool global = AwaitIpv6([](const NetworkIpv6Status &status)
                                          { return (status.reach == NETWORK_REACH_GLOBAL) &&
                                                   InUse(status, NETWORK_SOURCE_LINK_LOCAL) &&
                                                   InUse(status, NETWORK_SOURCE_SLAAC); },
                                          IPV6_WAIT);
            const NetworkValue<NetworkIpv6Status> status = GetIpv6Status(TEST_NIC_INTERFACE_NAME);

            if (!session.Check(global && status, "no link-local and SLAAC addresses came into use"))
            {
                return false;
            }

            slaac = *InUse(*status, NETWORK_SOURCE_SLAAC);

            const bool routed = (status->router_count == 1) && (Ipv6From(status->routers[0].address) == PEER6_LINK_LOCAL);

            session.Check(slaac.in_prefix(Ipv6(TEST_NIC_IPV6_PREFIX, 0), 64), "the SLAAC address isn't in the advertised prefix");
            session.Check(routed, "the peer isn't the only router");
            session.Check(Ipv6From(status->dns_server) == PEER6, "the advertised DNS server wasn't taken");
            session.context << "  ipv6: link-local and SLAAC addresses checked before use, router and DNS server advertised\n";

            return true;
        }

        void CheckPings6(Session &session, const ipv6_address &slaac)
        {
            TestNicReply reply = {};

            CheckPings(session, PEER6, 3, NetworkResult::SUCCESS, "ping6 the peer");
            CheckPings(session, PEER6_LINK_LOCAL, 3, NetworkResult::SUCCESS, "ping6 the peer's link-local address", PING_TIMEOUT, TEST_NIC_INTERFACE_NAME);
            CheckPings(session, REMOTE6, 3, NetworkResult::SUCCESS, "ping6 off-link, through the router");

            const PingOutcome unreachable = Ping(UNREACHABLE6, {.sequence_ = 1, .payload_length_ = PING_PAYLOAD}, PING_TIMEOUT);

            if (session.Check((unreachable.result_ == NetworkResult::UNREACHABLE) && (unreachable.responder_ == ip_address(PEER6)) &&
                                  (unreachable.error_type_ == 1) && (unreachable.error_code_ == 3),
                              "2001:db8:ffff::1 wasn't answered address unreachable"))
            {
                session.context << "  ping6 2001:db8:ffff::1: address unreachable, from the router\n";
            }

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");

            const uint32_t before = reply.ping6_replies;

            if (session.Check(Request6(TEST_NIC_REQUEST_PING6, KERNEL_PINGED, slaac, reply) == CHANNEL_SUCCESS, "the IPv6 ping request failed") &&
                session.Check(AwaitPeer([&](const TestNicReply &now)
                                        { return now.ping6_replies == before + KERNEL_PINGED; }),
                              "the kernel didn't answer the test NIC's IPv6 pings"))
            {
                session.context << "  pinged over IPv6 by the test NIC, after it solicited the address: 10 of 10 answered\n";
            }
        }

        void CheckServices6(Session &session)
        {
            constexpr size_t LENGTHS[] = {1, 1440, 1441, 3000};
            TestNicReply reply = {};
            const LookupOutcome resolved = Resolve(TEST_NIC_DNS_NAME, RESOLVE_TIMEOUT);

            if (session.Check((resolved.addresses_.size() == 1) && (resolved.addresses_.front() == ip_address(PEER6)),
                              "peer.tnic didn't resolve to the peer's IPv6 address alone"))
            {
                session.context << "  nslookup peer.tnic over IPv6: 2001:db8:0:2::2\n";
            }

            uint32_t echoed = 0;

            for (uint32_t i = 0; i < 5; i++)
            {
                byte_buffer<512> datagram;

                for (size_t b = 0; b < 100 * i + 1; b++)
                {
                    datagram.append(static_cast<uint8_t>(b + i));
                }

                const NetworkValue<UdpPayload> answer = UdpExchange(PEER6, minimaltcpip::udp_port(TEST_NIC_ECHO_PORT), datagram.view(), PING_TIMEOUT);

                echoed += (answer && equal_bytes(answer->view(), datagram.view())) ? 1 : 0;
            }

            if (session.Check(echoed == 5, "a UDP echo over IPv6 didn't come back intact"))
            {
                session.context << "  udp echo over IPv6: 5 of 5 datagrams back intact\n";
            }

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");

            const uint32_t accepted = reply.tcp6_accepted;
            bool intact = true;

            for (const size_t length : LENGTHS)
            {
                const TcpReply request = Patterned(length);

                intact = intact && Echoed(TcpExchange({.ip_address_ = PEER6, .port_ = tcp_port(TEST_NIC_TCP_ECHO_PORT)}, request.view(), TCP_TIMEOUT,
                                                      __os_dynamic_heap_resource),
                                          request.view());
            }

            if (session.Check(intact, "a TCP echo over IPv6 didn't come back intact") &&
                session.Check(PeerCounters(session, reply) && (reply.tcp6_accepted == accepted + 4), "the echoes weren't over IPv6"))
            {
                session.context << "  tcp over IPv6: echoes of 1 to 3000 bytes came back intact\n";
            }
        }

        //  With IPv4 as well, a name's IPv6 address is tried first, and its IPv4 one once that is refused.

        void CheckConnectByName(Session &session)
        {
            TestNicReply reply = {};

            if (!Configure(session) || !session.Check(PeerCounters(session, reply), "the counters request failed"))
            {
                return;
            }

            const uint32_t accepted = reply.tcp_accepted;
            const uint32_t accepted6 = reply.tcp6_accepted;
            const uint32_t resets = reply.tcp_resets_sent;
            const TcpReply request = Patterned(100);

            if (session.Check(Request(TEST_NIC_REQUEST_TCP6_REFUSE, 1, 0, reply) == CHANNEL_SUCCESS, "the refuse request failed") &&
                session.Check(Echoed(TcpExchange(TEST_NIC_DNS_NAME, tcp_port(TEST_NIC_TCP_ECHO_PORT), request.view(), TCP_TIMEOUT, __os_dynamic_heap_resource),
                                     request.view()),
                              "peer.tnic's echo didn't come back by name") &&
                session.Check(PeerCounters(session, reply) && (reply.tcp_resets_sent == resets + 1) && (reply.tcp_accepted == accepted + 1) &&
                                  (reply.tcp6_accepted == accepted6),
                              "the IPv6 address wasn't refused, then the IPv4 one used"))
            {
                session.context << "  tcp by name: refused over IPv6, then echoed over IPv4\n";
            }
        }

        //  The peer's own address, which it defends.

        void CheckDuplicate(Session &session)
        {
            const uint64_t conflicts = Count(Counter::IPV6_ADDRESS_CONFLICTS);
            minimaltcpip::ipv6_settings settings;

            settings.autoconfigure_ = false;
            settings.address_ = minimaltcpip::ipv6_prefix{.ip_address_ = PEER6, .length_ = 64};

            if (!session.Check(StartIpv6(TEST_NIC_INTERFACE_NAME, settings) == NetworkResult::SUCCESS, "IPv6 could not be started with the peer's address"))
            {
                return;
            }

            const bool refused = AwaitIpv6([](const NetworkIpv6Status &status)
                                           {
                                               for (uint32_t i = 0; i < status.address_count; i++)
                                               {
                                                   if ((Ipv6From(status.addresses[i].bytes) == PEER6) && (status.addresses[i].state == NETWORK_ADDRESS_CONFLICT))
                                                   {
                                                       return true;
                                                   }
                                               }

                                               return false; },
                                           IPV6_WAIT);

            if (session.Check(refused && (Count(Counter::IPV6_ADDRESS_CONFLICTS) == conflicts + 1), "the peer's address wasn't found taken"))
            {
                session.context << "  ipv6 static address: the peer's refused, found taken when checked\n";
            }

            session.Check(StopIpv6(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "IPv6 could not be stopped");
        }

        //  A link with no SLAAC prefix: first only the other configuration from DHCPv6, then a lease as well.

        void CheckDhcpv6(Session &session)
        {
            TestNicReply reply = {};

            if (!session.Check(PeerCounters(session, reply), "the counters request failed"))
            {
                return;
            }

            const TestNicReply before = reply;

            if (!session.Check(Request(TEST_NIC_REQUEST_SET_LEASE6, LEASE6_SECONDS, 0, reply) == CHANNEL_SUCCESS, "the lease request failed") ||
                !session.Check(Request(TEST_NIC_REQUEST_ADVERTISE, TEST_NIC_ADVERTISE_OTHER | TEST_NIC_ADVERTISE_NO_SLAAC, 0, reply) == CHANNEL_SUCCESS,
                               "the advertise request failed") ||
                !session.Check(StartIpv6(TEST_NIC_INTERFACE_NAME, {}) == NetworkResult::SUCCESS, "IPv6 could not be started"))
            {
                return;
            }

            const bool informed = AwaitIpv6([](const NetworkIpv6Status &status)
                                            { return status.dhcpv6_state == NETWORK_DHCPV6_INFORMED; },
                                            DHCPV6_WAIT);
            const NetworkValue<NetworkIpv6Status> other = GetIpv6Status(TEST_NIC_INTERFACE_NAME);

            if (session.Check(informed && other && (other->reach == NETWORK_REACH_LINK) && (other->other_configuration != 0) &&
                                  (Ipv6From(other->dns_server) == PEER6),
                              "the other configuration wasn't asked for") &&
                session.Check(PeerCounters(session, reply) && (reply.dhcpv6_informations == before.dhcpv6_informations + 1),
                              "no INFORMATION-REQUEST reached the server"))
            {
                session.context << "  dhcpv6: the other configuration asked for, and no address made\n";
            }

            if (!session.Check(Request(TEST_NIC_REQUEST_ADVERTISE, TEST_NIC_ADVERTISE_MANAGED | TEST_NIC_ADVERTISE_NO_SLAAC, 0, reply) == CHANNEL_SUCCESS,
                               "the advertise request failed"))
            {
                return;
            }

            const bool leased = AwaitIpv6([](const NetworkIpv6Status &status)
                                          { return (status.reach == NETWORK_REACH_GLOBAL) &&
                                                   (InUse(status, NETWORK_SOURCE_DHCPV6) == LEASE6); },
                                          DHCPV6_WAIT);
            const NetworkValue<NetworkIpv6Status> managed = GetIpv6Status(TEST_NIC_INTERFACE_NAME);

            if (!session.Check(leased && managed && (managed->managed != 0) && !InUse(*managed, NETWORK_SOURCE_SLAAC),
                               "2001:db8:0:2::15 wasn't leased, alone"))
            {
                return;
            }

            session.context << "  dhcpv6: 2001:db8:0:2::15 leased once a router asked, checked before use\n";
            CheckPings(session, PEER6, 3, NetworkResult::SUCCESS, "ping6 over the lease");

            const uint32_t renewals = reply.dhcpv6_renewals;

            if (session.Check(AwaitPeer([&](const TestNicReply &now)
                                        { return now.dhcpv6_renewals > renewals; }) &&
                                  AwaitIpv6([](const NetworkIpv6Status &status)
                                            { return (status.dhcpv6_state == NETWORK_DHCPV6_BOUND) &&
                                                     (Ipv6From(status.lease_address) == LEASE6); },
                                            DHCPV6_WAIT),
                              "the lease wasn't renewed"))
            {
                session.context << "  dhcpv6: the lease renewed, its address kept\n";
            }

            session.Check(PeerCounters(session, reply), "the counters request failed");

            const uint32_t releases = reply.dhcpv6_releases;

            if (session.Check(StopIpv6(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "IPv6 could not be stopped") &&
                session.Check(AwaitPeer([&](const TestNicReply &now)
                                        { return now.dhcpv6_releases == releases + 1; }),
                              "the lease wasn't released"))
            {
                session.context << "  dhcpv6: the lease released when IPv6 stopped\n";
            }
        }

        void CheckIpv6(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const NetworkInterface frames = Nic();
            const uint64_t ip_sent = Count(Counter::IP_SENT);
            const uint64_t ip_received = Count(Counter::IP_RECEIVED);
            const uint64_t ip_dropped = Count(Counter::IP_MALFORMED) + Count(Counter::IP_FRAGMENTS_DROPPED) + Count(Counter::IP_NOT_FOR_US) +
                                        Count(Counter::IP_UNKNOWN_PROTOCOLS);
            const uint64_t udp_sent = Count(Counter::UDP_SENT);
            const uint64_t udp_received = Count(Counter::UDP_RECEIVED);
            const uint64_t echo_replies = Count(Counter::ICMP_ECHO_REPLIES);
            const uint64_t echoes_answered = Count(Counter::ICMP_ECHOES_ANSWERED);
            const uint64_t dns_queries = Count(Counter::DNS_QUERIES_SENT);
            const uint64_t arp_requests = Count(Counter::ARP_REQUESTS_SENT);
            const uint64_t tcp_sent = Count(Counter::TCP_SENT);
            const uint64_t tcp_received = Count(Counter::TCP_RECEIVED);
            ipv6_address slaac;

            if (CheckSlaac(session, slaac))
            {
                CheckPings6(session, slaac);
                CheckServices6(session);
                CheckConnectByName(session);
            }

            session.Check(DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "tnic0 could not be deconfigured");
            session.Check(AwaitIpv6([](const NetworkIpv6Status &status)
                                    { return status.reach == NETWORK_REACH_OFF; },
                                    IPV6_WAIT),
                          "IPv6 stayed on after deconfiguring");

            CheckDuplicate(session);
            CheckDhcpv6(session);

            DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME);

            const NetworkInterface after = Nic();
            const uint64_t dropped = Count(Counter::IP_MALFORMED) + Count(Counter::IP_FRAGMENTS_DROPPED) + Count(Counter::IP_NOT_FOR_US) +
                                     Count(Counter::IP_UNKNOWN_PROTOCOLS);
            const uint64_t segments_sent = Count(Counter::TCP_SENT) - tcp_sent;
            const uint64_t segments_received = Count(Counter::TCP_RECEIVED) - tcp_received;

            session.context << minstd::format(buffer, "  ipv6 counts: frames_sent={} frames_received={} ip_sent={} ip_received={} ip_dropped={}",
                                              after.frames_sent - frames.frames_sent - segments_sent,
                                              after.frames_received - frames.frames_received - segments_received,
                                              Count(Counter::IP_SENT) - ip_sent - segments_sent, Count(Counter::IP_RECEIVED) - ip_received - segments_received,
                                              dropped - ip_dropped);
            session.context << minstd::format(buffer, " udp_sent={} udp_received={} icmp_echo_replies={} icmp_echoes_answered={}",
                                              Count(Counter::UDP_SENT) - udp_sent, Count(Counter::UDP_RECEIVED) - udp_received,
                                              Count(Counter::ICMP_ECHO_REPLIES) - echo_replies, Count(Counter::ICMP_ECHOES_ANSWERED) - echoes_answered);
            session.context << minstd::format(buffer, " dns_queries_sent={} arp_requests_sent={}\n", Count(Counter::DNS_QUERIES_SENT) - dns_queries,
                                              Count(Counter::ARP_REQUESTS_SENT) - arp_requests);
        }

        //  hello.bin case 26: a process that echoes frames through the rings, in the network service's place.

        class RingClient
        {
        public:
            static constexpr unsigned long SERVES = 0x1;
            static constexpr unsigned long EXPECT_BUSY = 0x2;

            RingClient(Session &session, unsigned long flags, const ChannelGrants &channels)
                : session_(session),
                  program_(session.context, "ring client", CASE, flags, channels)
            {
                session.Check(program_.Started(), "the ring client could not be started");
            }

            //  How many of its checks failed, or -1 if it never reported.

            int64_t AwaitReport() const
            {
                return program_.AwaitReport();
            }

            //  A statistic of its own, or -1.

            int64_t Read(minstd::string_view name) const
            {
                return program_.Read(name);
            }

            bool Echoes() const
            {
                const int64_t before = Read("counter");

                //  Two rounds: the one under way may have been all but done.

                for (uint32_t poll = 0; poll < MAX_POLLS; poll++)
                {
                    if (Read("counter") >= before + 2 * ROUND)
                    {
                        return true;
                    }

                    PhysicalTimer::Wait(milliseconds(POLL_MS));
                }

                return false;
            }

            bool MapsOnlyTheRings() const
            {
                auto task = session_.context.task_manager_.FindTask(program_.TaskId());

                if (!task.has_value())
                {
                    return false;
                }

                const uint64_t window = USER_CHANNEL_BASE + static_cast<uint64_t>(ChannelId::TEST_NIC) * USER_CHANNEL_SLOT;
                const AddressSpace *space = static_cast<task::TaskImpl &>(*task).UserAddressSpace();

                return (space != nullptr) && !space->IsMapped(window) && !space->IsMapped(window + CHANNEL_DATA_OFFSET) &&
                       !space->IsMapped(window + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET - 1) &&
                       space->IsMapped(window + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET) &&
                       space->IsMapped(window + CHANNEL_DATA_OFFSET + PACKET_RING_DATA_SIZE - 1);
            }

            //  Its last report, after which it exits.

            void Stop(const char *what) const
            {
                program_.SetGauge(STOP);
                session_.Check(program_.Finish() == 0, what);
            }

        private:
            static constexpr uint32_t CASE = 26;
            static constexpr int64_t STOP = 3;
            static constexpr int64_t ROUND = 200;

            Session &session_;
            const HelloProgram program_;
        };

        //  An exited client has the rings until it is released.

        bool AwaitFreeRings()
        {
            for (uint32_t poll = 0; (poll < MAX_POLLS) && RingsTaken(ChannelId::TEST_NIC); poll++)
            {
                PhysicalTimer::Wait(milliseconds(POLL_MS));
            }

            return !RingsTaken(ChannelId::TEST_NIC);
        }

        //  A program that serves a channel and has a NIC's rings, as a network service does.

        void CheckServingRingClient(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t failures = session.failures;
            const RingClient client(session, RingClient::SERVES,
                                    {.serves_ = CapabilityFor(ChannelId::TEST_ECHO), .calls_ = CapabilityFor(ChannelId::TEST_NIC)});
            uint32_t answered = 0;

            session.Check(client.AwaitReport() == 0, "the serving ring client's first checks failed");

            for (uint32_t i = 0; i < SERVED_CALLS; i++)
            {
                const uint8_t request = static_cast<uint8_t>(i);
                uint8_t reply = 0;
                size_t length = 0;

                const int result = GetChannel(ChannelId::TEST_ECHO).Call(&request, sizeof(request), &reply, sizeof(reply), length, CALL_TIMEOUT);

                answered += ((result == CHANNEL_SUCCESS) && (length == 1) && (reply == static_cast<uint8_t>(request + 1))) ? 1 : 0;
            }

            session.Check(answered == SERVED_CALLS, "the serving ring client left calls unanswered");
            session.Check(client.Echoes(), "the serving ring client's echoes stopped");
            client.Stop("the serving ring client failed");
            session.Check(AwaitFreeRings(), "the serving ring client kept the rings after it exited");

            if (session.failures == failures)
            {
                session.context << minstd::format(buffer, "  ring client that serves a channel: {} calls answered between its frames\n", answered);
            }
        }

        //  The client keeps its frames through a swap, and attaches to a new driver after a kill.

        void CheckRingClient(Session &session)
        {
            const ChannelGrants calls = {.calls_ = CapabilityFor(ChannelId::TEST_NIC) | CapabilityFor(ChannelId::TEST_ECHO)};

            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t failures = session.failures;
            const RingClient client(session, 0, calls);

            if (!session.Check(client.AwaitReport() == 0, "the ring client's first checks failed"))
            {
                client.Stop("the ring client failed");
                return;
            }

            session.Check(client.MapsOnlyTheRings(), "the ring client has more of the channel mapped than its rings, or less");
            session.Check(client.Echoes(), "the ring client's echoes stopped");

            RingClient(session, RingClient::EXPECT_BUSY, calls).Stop("a second client was not kept from the rings");

            const DriverStatus before = GetDriverStatus(DriverId::TEST_NIC);
            DriverStatus after = before;

            session.Check(SwapDriver(DriverId::TEST_NIC), "the swap was refused");

            (void)AwaitCondition(
                [&]()
                {
                    after = GetDriverStatus(DriverId::TEST_NIC);

                    return after.swaps + after.failed_swaps != before.swaps + before.failed_swaps;
                },
                SWAP_WAIT);

            session.Check((after.swaps == before.swaps + 1) && client.Echoes() && (client.Read("public") == 1), "the ring client lost its driver in a swap");

            RestartDriver(DriverId::TEST_NIC);

            for (uint32_t poll = 0; (poll < MAX_POLLS) && (client.Read("public") == 1); poll++)
            {
                PhysicalTimer::Wait(milliseconds(POLL_MS));
            }

            session.Check((client.Read("public") == 2) && client.Echoes(), "the ring client didn't attach to the new driver");

            const int64_t echoed = client.Read("counter");

            client.Stop("the ring client failed");
            session.Check(AwaitFreeRings(), "the ring client kept the rings after it exited");
            session.Check(GetDriverStatus(DriverId::TEST_NIC).starts == after.starts + 1, "the driver was restarted for more than the kill");

            if (session.failures == failures)
            {
                session.context << minstd::format(buffer, "  ring client: {} frames echoed, through a swap and a kill\n", echoed);
            }

            CheckServingRingClient(session);
        }

        void CheckLink(Session &session)
        {
            TestNicReply reply = {};

            session.Check(Request(TEST_NIC_REQUEST_SET_LINK, 0, 0, reply) == CHANNEL_SUCCESS, "the link-down request failed");
            session.Check(AwaitLink(false), "the link didn't go down");
            session.Check(Request(TEST_NIC_REQUEST_SET_LINK, 1, 0, reply) == CHANNEL_SUCCESS, "the link-up request failed");
            session.Check(AwaitLink(true), "the link didn't come back up");
            session.context << "  link down and up as the driver says\n";
        }
    } // namespace net_test

    void CLITestNetCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        using namespace net_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        context << "\ntest net: packet rings, and the network service's IP stack, TCP, DHCP, DHCPv6 and DNS, through the test NIC driver\n";

        Session session{context, 0};

        DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME); //  in case an earlier run stopped part way

        session.Check(!AwaitLink(true, milliseconds(0)), "the link was up with no driver");

        //  First the rings alone, with another client than the service.

        StopDriver(DriverId::NETWORK);
        StartDriver(DriverId::TEST_NIC);
        session.Check(AwaitFreeRings(), "the network service kept the rings after it was stopped");
        CheckRingClient(session);
        StartDriver(DriverId::NETWORK);

        const uint32_t first = AwaitDriver(0);

        if (session.Check(first != 0, "the network service didn't attach to the test NIC's driver"))
        {
            const NetworkInterface nic = Nic();

            session.Check(mac_address(nic.mac) == NIC, "the interface's address isn't the driver's");
            session.Check(nic.mtu == 1500U, "the interface's MTU isn't the driver's");
            session.context << minstd::format(buffer, "  driver {} up, MTU {}\n", first, nic.mtu);

            CheckGenerated(session);
            CheckLink(session);
            CheckKillMidBurst(session);
            CheckHostile(session, TEST_NIC_BREAK_RX_HEAD, "receive head out of range");
            CheckHostile(session, TEST_NIC_BREAK_OVERSIZE_SLOT, "oversize slot");
            CheckStack(session);
            CheckAddressing(session);
            CheckIpv6(session);
        }

        StopDriver(DriverId::TEST_NIC);

        session.Check(AwaitLink(false), "the link stayed up after the driver stopped");

        if (session.failures == 0)
        {
            context << "PASS: net test\n";
        }
        else
        {
            context << minstd::format(buffer, "FAIL: net test -- {} check(s) failed\n", session.failures);
        }
    }
} // namespace cli::commands
