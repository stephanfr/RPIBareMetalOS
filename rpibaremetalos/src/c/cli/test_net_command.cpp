// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <format>

#include "devices/physical_timer.h"
#include "net/icmp.h"
#include "net/network.h"
#include "net/ring_network_interface.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/tasks.h"
#include "uapi/packet_ring.h"

namespace cli::commands
{
    const CLITestNetCommand CLITestNetCommand::instance;

    namespace net_test
    {
        using minstd::chrono::microseconds;
        using minstd::chrono::milliseconds;

        constexpr uint32_t POLL_MS = 10;
        constexpr uint32_t MAX_POLLS = 1000; //  10 s
        constexpr milliseconds CALL_TIMEOUT(2000);
        constexpr uint64_t BURST_TIMEOUT_MS = 60000;
        constexpr uint32_t ECHO_FRAMES = 10000;
        constexpr uint32_t GENERATED_FRAMES = 10000;
        constexpr uint32_t IN_FLIGHT = PACKET_RING_SLOTS - 8; //  so an echo always finds room in the receive ring
        constexpr uint32_t ETHERNET_HEADER = 14;

        const MACAddress PEER(0x02, 0x54, 0x4E, 0x00, 0x00, 0x02);
        const MACAddress NIC(0x02, 0x54, 0x4E, 0x00, 0x00, 0x01);

        const IPv4Address KERNEL_ADDRESS(10, 0, 2, 15);
        const IPv4Address PEER_ADDRESS(TEST_NIC_PEER_ADDRESS);
        const IPv4Address REMOTE_ADDRESS(198, 51, 100, 7);
        const IPv4Address UNREACHABLE_ADDRESS(TEST_NIC_UNREACHABLE_ADDRESS);
        const IPv4Address SILENT_ADDRESS(10, 0, 2, 99);

        constexpr milliseconds PING_TIMEOUT(2000);
        constexpr milliseconds UNRESOLVED_TIMEOUT(6000);
        constexpr size_t PING_PAYLOAD = 56;
        constexpr uint32_t BURST_PINGS = 200;
        constexpr uint32_t KERNEL_PINGED = 10;

        uint8_t frame[PACKET_RING_MAX_FRAME];
        uint8_t received[PACKET_RING_MAX_FRAME];

        struct Session
        {
            CLISessionContext &context;
            RingNetworkInterface &nic;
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

        uint64_t NowMs()
        {
            return static_cast<uint64_t>(minstd::chrono::duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count());
        }

        void SetHeader(uint8_t *at, const MACAddress &destination, const MACAddress &source)
        {
            for (uint32_t i = 0; i < MACAddress::MAC_ADDRESS_LENGTH; i++)
            {
                at[i] = destination[i];
                at[MACAddress::MAC_ADDRESS_LENGTH + i] = source[i];
            }

            at[12] = static_cast<uint8_t>(TEST_NIC_ETHERTYPE >> 8);
            at[13] = static_cast<uint8_t>(TEST_NIC_ETHERTYPE & 0xFF);
        }

        bool HeaderIs(const uint8_t *at, const MACAddress &destination, const MACAddress &source)
        {
            for (uint32_t i = 0; i < MACAddress::MAC_ADDRESS_LENGTH; i++)
            {
                if ((at[i] != destination[i]) || (at[MACAddress::MAC_ADDRESS_LENGTH + i] != source[i]))
                {
                    return false;
                }
            }

            return (at[12] == static_cast<uint8_t>(TEST_NIC_ETHERTYPE >> 8)) && (at[13] == static_cast<uint8_t>(TEST_NIC_ETHERTYPE & 0xFF));
        }

        //  The test NIC's generated payload: the sequence number, little-endian, then (sequence + offset) bytes.

        bool PayloadIs(const uint8_t *payload, size_t length, uint32_t sequence)
        {
            for (size_t offset = 0; offset < length; offset++)
            {
                const uint8_t expected = (offset < 4) ? static_cast<uint8_t>(sequence >> (8 * offset))
                                                      : static_cast<uint8_t>(sequence + offset);

                if (payload[offset] != expected)
                {
                    return false;
                }
            }

            return true;
        }

        size_t EchoLength(uint32_t index)
        {
            return 60 + (index * 13) % (PACKET_RING_MAX_FRAME - 60 + 1);
        }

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

        void Drain(NetworkInterface &nic)
        {
            size_t length;

            while (nic.Receive(received, sizeof(received), length))
            {
            }
        }

        //  The driver serving the channel as a process other than 'previous', with its link as 'up'; its process id,
        //      or 0.

        uint32_t AwaitDriver(NetworkInterface &nic, uint32_t previous, bool up)
        {
            for (uint32_t poll = 0; poll < MAX_POLLS; poll++)
            {
                const DriverStatus status = GetDriverStatus(DriverId::TEST_NIC);

                if ((status.state == DriverState::RUNNING) && (status.process_id != 0) && (status.process_id != previous) &&
                    (GetChannel(ChannelId::TEST_NIC).Server() == status.process_id) && (nic.LinkUp() == up))
                {
                    return status.process_id;
                }

                nic.WaitForActivity(milliseconds(POLL_MS));
            }

            return 0;
        }

        bool AwaitLink(NetworkInterface &nic, bool up)
        {
            for (uint32_t poll = 0; poll < MAX_POLLS; poll++)
            {
                if (nic.LinkUp() == up)
                {
                    return true;
                }

                nic.WaitForActivity(milliseconds(POLL_MS));
            }

            return false;
        }

        //  'count' frames out, each echoed back, source and destination swapped, at most IN_FLIGHT at a time.

        void CheckEcho(Session &session, uint32_t count, const char *label)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const MACAddress self = session.nic.Address();
            const uint64_t deadline = NowMs() + BURST_TIMEOUT_MS;
            uint32_t sent = 0;
            uint32_t echoed = 0;
            uint32_t full = 0;

            while ((echoed < count) && (NowMs() < deadline))
            {
                while ((sent < count) && (sent - echoed < IN_FLIGHT))
                {
                    const size_t length = EchoLength(sent);

                    SetHeader(frame, PEER, self);

                    for (size_t i = ETHERNET_HEADER; i < length; i++)
                    {
                        frame[i] = static_cast<uint8_t>(sent * 7 + i);
                    }

                    const NetworkInterface::TransmitResult result = session.nic.Transmit(frame, length);

                    if (result == NetworkInterface::TransmitResult::FULL)
                    {
                        full++;
                        break;
                    }

                    if (!session.Check(result == NetworkInterface::TransmitResult::SENT, "a transmit failed"))
                    {
                        session.context << minstd::format(buffer, "  {}: {} of {} sent, {}\n", label, sent, count, ToString(result));
                        return;
                    }

                    sent++;
                }

                size_t length = 0;
                bool any = false;

                while (session.nic.Receive(received, sizeof(received), length))
                {
                    any = true;

                    bool intact = (length == EchoLength(echoed)) && HeaderIs(received, self, PEER);

                    for (size_t i = ETHERNET_HEADER; intact && (i < length); i++)
                    {
                        intact = (received[i] == static_cast<uint8_t>(echoed * 7 + i));
                    }

                    if (!session.Check(intact, "an echo was not the frame sent, or came out of order"))
                    {
                        session.context << minstd::format(buffer, "  {}: echo {} of length {}\n", label, echoed, length);
                        return;
                    }

                    echoed++;
                }

                if (!any)
                {
                    session.nic.WaitForActivity(milliseconds(POLL_MS));
                }
            }

            if (session.Check(echoed == count, "echoes stopped arriving"))
            {
                session.context << minstd::format(buffer, "  {}: {} frames echoed intact ({} waits for a full ring)\n", label, echoed, full);
            }
            else
            {
                session.context << minstd::format(buffer, "  {}: {} of {} echoed\n", label, echoed, count);
            }
        }

        //  'count' frames from the driver, in sequence; how many arrived.

        uint32_t ReceiveGenerated(Session &session, uint32_t count, uint32_t length, uint32_t stop_after)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint64_t deadline = NowMs() + BURST_TIMEOUT_MS;
            uint32_t arrived = 0;

            while ((arrived < count) && (arrived < stop_after) && (NowMs() < deadline))
            {
                size_t received_length = 0;

                if (!session.nic.Receive(received, sizeof(received), received_length))
                {
                    session.nic.WaitForActivity(milliseconds(POLL_MS));
                    continue;
                }

                const bool intact = (received_length == length) && HeaderIs(received, NIC, PEER) &&
                                    PayloadIs(received + ETHERNET_HEADER, length - ETHERNET_HEADER, arrived);

                if (!session.Check(intact, "a generated frame was wrong, or out of sequence"))
                {
                    session.context << minstd::format(buffer, "  frame {} of length {}\n", arrived, received_length);
                    return arrived;
                }

                arrived++;
            }

            return arrived;
        }

        void CheckGenerated(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply = {};
            const uint32_t length = 300;

            if (!session.Check(Request(TEST_NIC_REQUEST_GENERATE, GENERATED_FRAMES, length, reply) == CHANNEL_SUCCESS, "the generate request failed"))
            {
                return;
            }

            const uint32_t arrived = ReceiveGenerated(session, GENERATED_FRAMES, length, GENERATED_FRAMES);

            if (session.Check(arrived == GENERATED_FRAMES, "generated frames stopped arriving"))
            {
                session.context << minstd::format(buffer, "  {} generated frames received in sequence\n", arrived);
            }
        }

        //  Kills the driver part way through a long burst: the frames stop, the link goes down, and a new driver
        //      brings it back up with empty rings.

        void CheckKillMidBurst(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply = {};
            const uint32_t before = GetDriverStatus(DriverId::TEST_NIC).process_id;

            if (!session.Check(Request(TEST_NIC_REQUEST_GENERATE, 1000000, 200, reply) == CHANNEL_SUCCESS, "the long generate request failed"))
            {
                return;
            }

            session.Check(ReceiveGenerated(session, 1000000, 200, 500) == 500, "the long burst didn't start");

            RestartDriver(DriverId::TEST_NIC);

            session.Check(AwaitLink(session.nic, false), "the link stayed up after the driver was killed");

            const uint32_t after = AwaitDriver(session.nic, before, true);

            if (!session.Check(after != 0, "no new driver brought the link back up"))
            {
                return;
            }

            Drain(session.nic);

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");
            session.Check(reply.frames_generated == 0, "the new driver kept generating");

            session.context << minstd::format(buffer, "  driver {} killed mid-burst; driver {} serves the rings\n", before, after);

            CheckEcho(session, 100, "after the kill");
        }

        //  A driver that breaks the protocol is restarted and counted; its successor works.

        void CheckHostile(Session &session, uint32_t how, const char *label)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply = {};
            const uint32_t before = GetDriverStatus(DriverId::TEST_NIC).process_id;
            const uint32_t errors = session.nic.ProtocolErrors();

            if (!session.Check(Request(TEST_NIC_REQUEST_BREAK_RING, how, 0, reply) == CHANNEL_SUCCESS, "the break request failed"))
            {
                return;
            }

            //  The kernel finds a broken ring when it next reads it, and a bad post at once.

            for (uint32_t poll = 0; (poll < MAX_POLLS) && (session.nic.ProtocolErrors() == errors); poll++)
            {
                Drain(session.nic);
                session.nic.WaitForActivity(milliseconds(POLL_MS));
            }

            session.Check(session.nic.ProtocolErrors() == errors + 1, "the protocol error was not caught");
            session.Check(session.nic.Transmit(frame, 60) != NetworkInterface::TransmitResult::SENT, "a broken driver was given a frame");

            const uint32_t after = AwaitDriver(session.nic, before, true);

            if (!session.Check(after != 0, "the driver wasn't restarted after its protocol error"))
            {
                return;
            }

            session.context << minstd::format(buffer, "  {}: caught, driver {} replaced by {}\n", label, before, after);

            CheckEcho(session, 50, label);
        }

        using Counter = NetworkStack::Counter;
        using EchoState = NetworkStack::EchoState;

        uint64_t Count(Counter counter)
        {
            return GetNetworkCounter(counter);
        }

        //  'count' pings to 'destination', each expected to end as 'expected'; how many did.

        uint32_t CheckPings(Session &session, IPv4Address destination, uint32_t count, EchoState expected, const char *label,
                            milliseconds timeout = PING_TIMEOUT)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            uint32_t matched = 0;
            uint64_t round_trips_us = 0;

            for (uint32_t sequence = 1; sequence <= count; sequence++)
            {
                const PingResult result = Ping(destination, static_cast<uint16_t>(sequence), PING_PAYLOAD, timeout);

                if (result.state != expected)
                {
                    session.Check(false, "a ping ended differently");
                    session.context << minstd::format(buffer, "  {}: ping {} ended {}, not {}\n", label, sequence, ToString(result.state),
                                                      ToString(expected));
                    break;
                }

                matched++;
                round_trips_us += result.round_trip_us;
            }

            if (matched == count)
            {
                session.context << minstd::format(buffer, "  {}: {} of {} {} ({} us average)\n", label, matched, count, ToString(expected),
                                                  round_trips_us / ((count > 0) ? count : 1));
            }

            return matched;
        }

        bool HasNeighbour(IPv4Address address, const MACAddress &hardware)
        {
            ArpCache::Entry entries[ArpCache::ENTRIES];
            const uint32_t count = GetNeighbours(TEST_NIC_INTERFACE_NAME, entries, ArpCache::ENTRIES);

            for (uint32_t i = 0; i < count; i++)
            {
                if ((entries[i].address == address) && (entries[i].state == ArpCache::State::RESOLVED) && (entries[i].hardware == hardware))
                {
                    return true;
                }
            }

            return false;
        }

        bool Configure(Session &session)
        {
            NetworkStack::Configuration configuration;

            configuration.address = KERNEL_ADDRESS;
            configuration.prefix_length = 24;
            configuration.gateway = PEER_ADDRESS;

            return session.Check(ConfigureNetworkInterface(TEST_NIC_INTERFACE_NAME, configuration) == NetworkResult::SUCCESS,
                                 "tnic0 could not be configured");
        }

        //  Until 'done' holds or the poll limit passes.

        template <typename Done>
        bool AwaitCondition(Done &&done)
        {
            for (uint32_t poll = 0; poll < MAX_POLLS; poll++)
            {
                if (done())
                {
                    return true;
                }

                task::Task::GetTask().SleepFor(milliseconds(POLL_MS));
            }

            return done();
        }

        void CheckResolution(Session &session)
        {
            const uint64_t requests = Count(Counter::ARP_REQUESTS_SENT);

            CheckPings(session, PEER_ADDRESS, 5, EchoState::REPLIED, "ping the gateway");
            session.Check(Count(Counter::ARP_REQUESTS_SENT) == requests + 1, "the gateway took more than one ARP request");
            session.Check(HasNeighbour(PEER_ADDRESS, PEER), "the gateway isn't in the ARP cache");

            CheckPings(session, REMOTE_ADDRESS, 3, EchoState::REPLIED, "ping off-link, through the gateway");

            const PingResult unreachable = Ping(UNREACHABLE_ADDRESS, 1, PING_PAYLOAD, PING_TIMEOUT);

            session.Check((unreachable.state == EchoState::UNREACHABLE) && (unreachable.error_type == ICMP_DESTINATION_UNREACHABLE) &&
                              (unreachable.error_code == 1) && (unreachable.responder == PEER_ADDRESS),
                          "host unreachable from the gateway didn't end the ping");
            session.context << "  ping 192.0.2.1: host unreachable, from the gateway\n";

            const uint64_t failures = Count(Counter::ARP_FAILURES);

            CheckPings(session, SILENT_ADDRESS, 1, EchoState::UNRESOLVED, "ping a silent neighbour", UNRESOLVED_TIMEOUT);
            session.Check(Count(Counter::ARP_FAILURES) == failures + 1, "the failed resolution wasn't counted");
        }

        //  The first ARP request is lost; the retry gets through.

        void CheckArpRetry(Session &session)
        {
            TestNicReply reply = {};

            if (!Configure(session) ||
                !session.Check(Request(TEST_NIC_REQUEST_DISCARD, 1, 0, reply) == CHANNEL_SUCCESS, "the discard request failed"))
            {
                return;
            }

            const uint64_t requests = Count(Counter::ARP_REQUESTS_SENT);

            CheckPings(session, PEER_ADDRESS, 1, EchoState::REPLIED, "ping after a lost ARP request", milliseconds(3000));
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

            if (!session.Check(Request(TEST_NIC_REQUEST_PING, KERNEL_PINGED, 0, reply, KERNEL_ADDRESS.Value()) == CHANNEL_SUCCESS,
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

            if (!session.Check(Request(TEST_NIC_REQUEST_SEND_HOSTILE, 0, 0, reply, KERNEL_ADDRESS.Value()) == CHANNEL_SUCCESS,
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
            session.context << "  malformed IP, ICMP and ARP: each counted and ignored\n";

            CheckPings(session, PEER_ADDRESS, 3, EchoState::REPLIED, "ping after the malformed frames");
        }

        void CheckRestartWhileConfigured(Session &session)
        {
            const uint32_t before = GetDriverStatus(DriverId::TEST_NIC).process_id;

            RestartDriver(DriverId::TEST_NIC);

            session.Check(AwaitLink(session.nic, false), "the link stayed up after the driver was killed");

            if (session.Check(AwaitDriver(session.nic, before, true) != 0, "no new driver brought the link back up"))
            {
                CheckPings(session, PEER_ADDRESS, 3, EchoState::REPLIED, "ping after a driver restart");
            }
        }

        //  The IPv4 stack over the test NIC, then the interface handed back.

        void CheckBlast(Session &session);

        void CheckStack(Session &session)
        {
            NetworkStack::Configuration configuration;

            if (!Configure(session))
            {
                return;
            }

            CheckResolution(session);
            CheckArpRetry(session);
            CheckAnswersPings(session);
            CheckHostileFrames(session);
            CheckPings(session, PEER_ADDRESS, BURST_PINGS, EchoState::REPLIED, "ping burst");
            CheckBlast(session);
            CheckRestartWhileConfigured(session);

            session.Check(DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "tnic0 could not be deconfigured");
            session.Check(!GetNetworkInterfaceConfiguration(TEST_NIC_INTERFACE_NAME, configuration), "tnic0 stayed configured");
            session.Check(Ping(PEER_ADDRESS, 1, PING_PAYLOAD, PING_TIMEOUT).state == EchoState::NO_ROUTE, "a ping found a route with nothing configured");

            Drain(session.nic);
            CheckEcho(session, 50, "raw frames after deconfiguring");
        }

        //  DHCP, DNS and UDP, through the test NIC's servers at the peer.

        constexpr uint32_t LEASE_SECONDS = 10;              //  so the renewal comes 5 s in, after the DNS and UDP checks
        constexpr milliseconds LEASE_WAIT(12000);
        constexpr milliseconds RESOLVE_TIMEOUT(8000);
        constexpr milliseconds SILENT_PORT_TIMEOUT(300);
        constexpr uint32_t UDP_ECHOES = 20;
        constexpr uint16_t SILENT_PORT = 9;
        const IPv4Address LEASE_ADDRESS(TEST_NIC_LEASE_ADDRESS);

        NetworkStack::DhcpStatus DhcpNow()
        {
            NetworkStack::DhcpStatus status;

            GetDhcpStatus(TEST_NIC_INTERFACE_NAME, status);

            return status;
        }

        //  Until 'done' holds of the DHCP client, or 'timeout' passes.

        template <typename Done>
        bool AwaitDhcp(Done &&done, milliseconds timeout)
        {
            const uint64_t deadline = NowMs() + static_cast<uint64_t>(timeout.count());

            while (NowMs() < deadline)
            {
                if (done(DhcpNow()))
                {
                    return true;
                }

                task::Task::GetTask().SleepFor(milliseconds(POLL_MS));
            }

            return done(DhcpNow());
        }

        bool Bound(const NetworkStack::DhcpStatus &status)
        {
            return status.state == DhcpClient::State::BOUND;
        }

        bool ConfiguredByLease(Session &session)
        {
            NetworkStack::Configuration configuration;

            return session.Check(GetNetworkInterfaceConfiguration(TEST_NIC_INTERFACE_NAME, configuration) &&
                                     (configuration.address == LEASE_ADDRESS) && (configuration.prefix_length == 24) &&
                                     (configuration.gateway == PEER_ADDRESS) && (configuration.dns_server == PEER_ADDRESS),
                                 "the interface's configuration isn't the lease's");
        }

        //  The first DISCOVER is lost; the retry gets the lease.

        bool CheckLease(Session &session, NetworkStack::DhcpStatus &leased)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            IPv4Address::ToStringBuffer address;
            IPv4Address::ToStringBuffer gateway;
            TestNicReply reply = {};

            if (!session.Check(Request(TEST_NIC_REQUEST_SET_LEASE, LEASE_SECONDS, 0, reply) == CHANNEL_SUCCESS, "the lease request failed") ||
                !session.Check(Request(TEST_NIC_REQUEST_DISCARD, 1, 0, reply) == CHANNEL_SUCCESS, "the discard request failed") ||
                !session.Check(StartDhcp(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "DHCP didn't start on tnic0"))
            {
                return false;
            }

            if (!session.Check(AwaitDhcp(Bound, LEASE_WAIT), "no lease within 12 s"))
            {
                return false;
            }

            const NetworkStack::DhcpStatus status = DhcpNow();

            leased = status;
            session.Check(status.statistics.discovers == 2, "the lost DISCOVER wasn't sent again, once");
            session.Check(status.lease.lease_seconds == LEASE_SECONDS, "the lease isn't the server's length");

            if (ConfiguredByLease(session))
            {
                session.context << minstd::format(buffer, "  dhcp: {}/24 leased after a lost DISCOVER, gateway and DNS {}\n",
                                                  status.lease.address.ToString(address), status.lease.gateway.ToString(gateway));
            }

            return true;
        }

        void CheckDns(Session &session)
        {
            TestNicReply reply = {};

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");

            const uint32_t answered = reply.dns_answered;
            const ResolveResult first = Resolve(TEST_NIC_DNS_NAME, RESOLVE_TIMEOUT);
            const ResolveResult second = Resolve("PEER.tnic.", RESOLVE_TIMEOUT);

            session.Check((first.state == NetworkStack::LookupState::RESOLVED) && (first.address == PEER_ADDRESS) && !first.cached &&
                              (first.queries == 1),
                          "peer.tnic didn't resolve to the peer with one query");
            session.Check((second.state == NetworkStack::LookupState::RESOLVED) && (second.address == PEER_ADDRESS) && second.cached,
                          "the second lookup, in other case and with a trailing dot, didn't come from the cache");
            session.Check((Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) && (reply.dns_answered == answered + 1),
                          "the cached lookup reached the server");
            session.context << "  nslookup peer.tnic: 10.0.2.2, then from the cache\n";

            const ResolveResult missing = Resolve("nowhere.tnic", RESOLVE_TIMEOUT);

            session.Check((missing.state == NetworkStack::LookupState::NOT_FOUND) && (missing.queries == 1), "nowhere.tnic wasn't a name error");

            const ResolveResult retried = (Request(TEST_NIC_REQUEST_DISCARD, 1, 0, reply) == CHANNEL_SUCCESS)
                                              ? Resolve("lost.tnic", RESOLVE_TIMEOUT)
                                              : ResolveResult{NetworkStack::LookupState::FREE, IPv4Address(), false, 0};

            session.Check((retried.state == NetworkStack::LookupState::NOT_FOUND) && (retried.queries == 2), "a lost query wasn't sent again, once");
            session.Check(Resolve("bad..name", RESOLVE_TIMEOUT).state == NetworkStack::LookupState::BAD_NAME, "a malformed name was looked up");
            session.context << "  nslookup nowhere.tnic: not found; a lost query sent again; a bad name refused\n";

            const ResolveResult by_name = Resolve(TEST_NIC_DNS_NAME, RESOLVE_TIMEOUT);

            if (session.Check(by_name.state == NetworkStack::LookupState::RESOLVED, "peer.tnic stopped resolving"))
            {
                CheckPings(session, by_name.address, 3, EchoState::REPLIED, "ping peer.tnic");
            }
        }

        //  Datagrams of every size from empty to the largest, each echoed intact; one to a port nobody answers.

        void CheckUdpEcho(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            uint32_t intact = 0;

            for (uint32_t i = 0; i < UDP_ECHOES; i++)
            {
                const size_t length = (i * 79) % (NetworkStack::MAX_UDP_PAYLOAD + 1);
                size_t reply_length = 0;

                for (size_t k = 0; k < length; k++)
                {
                    frame[k] = static_cast<uint8_t>(i * 3 + k);
                }

                const UdpExchangeResult result =
                    UdpExchange(PEER_ADDRESS, TEST_NIC_ECHO_PORT, frame, length, received, sizeof(received), reply_length, PING_TIMEOUT);

                bool same = (result == UdpExchangeResult::REPLIED) && (reply_length == length);

                for (size_t k = 0; same && (k < length); k++)
                {
                    same = (received[k] == frame[k]);
                }

                if (!session.Check(same, "a UDP echo didn't come back intact"))
                {
                    session.context << minstd::format(buffer, "  udp echo {} of {} bytes: {}, {} bytes back\n", i, length, ToString(result), reply_length);
                    return;
                }

                intact++;
            }

            size_t reply_length = 0;

            session.Check(UdpExchange(PEER_ADDRESS, SILENT_PORT, frame, 8, received, sizeof(received), reply_length, SILENT_PORT_TIMEOUT) ==
                              UdpExchangeResult::TIMED_OUT,
                          "a port nobody serves answered");
            session.context << minstd::format(buffer, "  udp echo: {} of {} datagrams back intact; a silent port timed out\n", intact, UDP_ECHOES);
        }

        //  A second of datagrams to a port the peer ignores: each one the interface took reaches the driver, and the
        //      interface counts every frame and byte.

        constexpr milliseconds BLAST_TIME(1000);
        constexpr size_t BLAST_PAYLOAD = 1472;
        constexpr size_t BLAST_FRAME = 1514;
        constexpr uint64_t BLAST_DRAIN_MS = 2000;

        void CheckBlast(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            TestNicReply reply;

            if (!session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed"))
            {
                return;
            }

            const uint32_t ignored = reply.frames_ignored;
            const InterfaceCounters before = session.nic.Counters();
            const UdpBlastResult result = UdpBlast(PEER_ADDRESS, SILENT_PORT, BLAST_PAYLOAD, BLAST_TIME);

            if (!session.Check((result.state == UdpExchangeResult::REPLIED) && (result.datagrams > 0), "the blast sent nothing"))
            {
                return;
            }

            const InterfaceCounters after = session.nic.Counters();
            const uint64_t start = NowMs();

            while ((Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) && (reply.frames_ignored - ignored < result.datagrams) &&
                   (NowMs() - start < BLAST_DRAIN_MS))
            {
                session.nic.WaitForActivity(milliseconds(POLL_MS));
            }

            session.Check(reply.frames_ignored - ignored == result.datagrams, "the driver didn't get every datagram the interface took");
            session.Check(after.frames_sent - before.frames_sent >= result.datagrams, "the interface didn't count every frame sent");
            session.Check(after.bytes_sent - before.bytes_sent >= result.datagrams * BLAST_FRAME, "the interface didn't count every byte sent");
            session.context << minstd::format(buffer, "  blast: {} datagrams in {} ms, the ring full {} time(s), all reached the driver\n",
                                              result.datagrams, result.elapsed_us / 1000, result.full_waits);
        }

        //  The first renewal, counted from the lease, so a slow run of the checks before can't make this wait for a second.

        void CheckRenewal(Session &session, uint32_t renewals)
        {
            if (session.Check(AwaitDhcp([&](const NetworkStack::DhcpStatus &status)
                                        { return Bound(status) && (status.statistics.renewals > renewals); },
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
            const NetworkStack::DhcpStatus before = DhcpNow();

            if (!session.Check(Request(TEST_NIC_REQUEST_NAK, 1, 0, reply) == CHANNEL_SUCCESS, "the NAK request failed"))
            {
                return;
            }

            const bool leased_again = AwaitDhcp(
                [&](const NetworkStack::DhcpStatus &status)
                { return Bound(status) && (status.statistics.losses > before.statistics.losses) && (status.statistics.leases > before.statistics.leases); },
                LEASE_WAIT);

            if (session.Check(leased_again, "a NAK didn't end the lease, or no new lease followed") && ConfiguredByLease(session))
            {
                session.Check(DhcpNow().statistics.naks == before.statistics.naks + 1, "the NAK wasn't counted");
                session.context << "  dhcp: a NAK at renewal lost the lease, and a new one followed\n";
                CheckPings(session, PEER_ADDRESS, 3, EchoState::REPLIED, "ping over the new lease");
            }
        }

        void CheckRelease(Session &session)
        {
            TestNicReply reply = {};

            session.Check(Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS, "the counters request failed");

            const uint32_t releases = reply.dhcp_releases;

            session.Check(DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME) == NetworkResult::SUCCESS, "tnic0 could not be deconfigured");

            if (session.Check(AwaitCondition([&]()
                                             { return (Request(TEST_NIC_REQUEST_COUNTERS, 0, 0, reply) == CHANNEL_SUCCESS) &&
                                                      (reply.dhcp_releases == releases + 1); }),
                              "the lease wasn't released"))
            {
                session.context << "  dhcp: the lease released on deconfiguring\n";
            }

            session.Check(Resolve(TEST_NIC_DNS_NAME, RESOLVE_TIMEOUT).state == NetworkStack::LookupState::RESOLVED,
                          "the cache didn't outlive the interface");
            session.Check(Resolve("nowhere.tnic", RESOLVE_TIMEOUT).state == NetworkStack::LookupState::NO_SERVER,
                          "a lookup found a DNS server with nothing configured");
        }

        void CheckAddressing(Session &session)
        {
            NetworkStack::DhcpStatus leased;

            if (!CheckLease(session, leased))
            {
                DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME);
                return;
            }

            CheckPings(session, PEER_ADDRESS, 3, EchoState::REPLIED, "ping over the lease");
            CheckDns(session);
            CheckUdpEcho(session);
            CheckRenewal(session, leased.statistics.renewals);
            CheckNak(session);
            CheckRelease(session);

            Drain(session.nic);
        }

        void CheckLinkPosts(Session &session)
        {
            TestNicReply reply = {};

            session.Check(Request(TEST_NIC_REQUEST_SET_LINK, 0, 0, reply) == CHANNEL_SUCCESS, "the link-down request failed");
            session.Check(AwaitLink(session.nic, false), "the link didn't go down");
            session.Check(session.nic.Transmit(frame, 60) == NetworkInterface::TransmitResult::LINK_DOWN, "a frame was sent with the link down");
            session.Check(Request(TEST_NIC_REQUEST_SET_LINK, 1, 0, reply) == CHANNEL_SUCCESS, "the link-up request failed");
            session.Check(AwaitLink(session.nic, true), "the link didn't come back up");
            session.context << "  link down and up through status posts\n";
        }
    } // namespace net_test

    void CLITestNetCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        using namespace net_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        context << "\ntest net: packet rings and the IPv4 stack, DHCP and DNS through the test NIC driver\n";

        NetworkInterface *interface = FindNetworkInterface(TEST_NIC_INTERFACE_NAME);

        if (interface == nullptr)
        {
            context << "FAIL: net test -- no test NIC interface\n";
            return;
        }

        Session session{context, *static_cast<RingNetworkInterface *>(interface), 0};

        DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME); //  in case an earlier run stopped part way

        session.Check(!session.nic.LinkUp(), "the link was up with no driver");
        session.Check(session.nic.Transmit(frame, 60) == NetworkInterface::TransmitResult::LINK_DOWN, "a frame was sent with no driver");

        StartDriver(DriverId::TEST_NIC);

        const uint32_t first = AwaitDriver(session.nic, 0, true);

        if (session.Check(first != 0, "the test NIC driver didn't bring its link up"))
        {
            session.Check(session.nic.Address() == NIC, "the interface's address isn't the driver's");
            session.Check(session.nic.MTU() == 1500, "the interface's MTU isn't the driver's");
            session.context << minstd::format(buffer, "  driver {} up, MTU {}\n", first, session.nic.MTU());

            Drain(session.nic);
            CheckEcho(session, ECHO_FRAMES, "echo");
            CheckGenerated(session);
            CheckLinkPosts(session);
            CheckKillMidBurst(session);
            CheckHostile(session, TEST_NIC_BREAK_RX_HEAD, "receive head out of range");
            CheckHostile(session, TEST_NIC_BREAK_OVERSIZE_SLOT, "oversize slot");
            CheckHostile(session, TEST_NIC_BREAK_BAD_POST, "unknown post");
            CheckStack(session);
            CheckAddressing(session);
        }

        StopDriver(DriverId::TEST_NIC);

        session.Check(AwaitLink(session.nic, false), "the link stayed up after the driver stopped");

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
