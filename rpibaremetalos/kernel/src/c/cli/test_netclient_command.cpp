// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  test netclient: hello.bin, which only the kernel starts with rights of the test's choosing, as a client of the network service,
//      and in the service's place as the client of the test NIC's rings.

#include "cli/test_command.h"

#include <format>

#include "cli/hello_program.h"
#include "devices/physical_timer.h"
#include "net/network.h"
#include "platform/address_space_layout.h"
#include "services/program_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"
#include "task/task_manager_impl.h"
#include "task/tasks.h"
#include "uapi/packet_ring.h"

namespace cli::commands
{
    const CLITestNetClientCommand CLITestNetClientCommand::instance;

    namespace netclient_test
    {
        using minimaltcpip::ipv4_address;
        using minstd::chrono::milliseconds;

        constexpr milliseconds POLL(10);
        constexpr milliseconds SWAP_LIMIT(36000); //  the program manager gives a new process 30 s to load
        constexpr milliseconds CALL_TIMEOUT(2000);
        constexpr uint32_t SERVED_CALLS = 200;

        struct Session
        {
            CLISessionContext &context;
            uint32_t failures;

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
        };

        template <typename Done>
        bool Await(Done &&done, milliseconds limit = milliseconds(10000))
        {
            const auto deadline = PhysicalTimer::Now() + limit;

            while (PhysicalTimer::Now() < deadline)
            {
                if (done())
                {
                    return true;
                }

                task::Task::GetTask().SleepFor(POLL);
            }

            return done();
        }

        //  hello.bin case 27: a program with sockets.  The first exits with connections open, which the others can only have once
        //      they are closed.

        constexpr uint32_t SOCKET_CASE = 27;
        const GrantTable SOCKETS = GrantTable::Of(ChannelGrant{.channel_ = ChannelId::NETWORK});

        void CheckProgram(Session &session)
        {
            constexpr uint32_t LEAVES_THEM_OPEN = 1;
            const uint32_t failures = session.failures;

            session.Check(HelloProgram(session.context, "socket client", SOCKET_CASE, LEAVES_THEM_OPEN, SOCKETS).Finish() == 0, "the first program failed");
            session.Check(HelloProgram(session.context, "socket client", SOCKET_CASE, LEAVES_THEM_OPEN, SOCKETS).Finish() == 0, "the second program failed");
            session.Check(HelloProgram(session.context, "socket client", SOCKET_CASE, 0, SOCKETS).Finish() == 0, "the third program failed");

            if (session.failures == failures)
            {
                session.context << "  a program: kept to its share, its stream echoed intact, and what two others left open was closed\n";
            }
        }

        bool Swap(ProgramId id)
        {
            const ProgramStatus before = GetProgramStatus(id);
            const auto ended = [&]()
            {
                const ProgramStatus now = GetProgramStatus(id);

                return now.swaps + now.failed_swaps != before.swaps + before.failed_swaps;
            };

            return SwapProgram(id) && Await(ended, SWAP_LIMIT) && (GetProgramStatus(id).swaps == before.swaps + 1);
        }

        //  It streams on one of its connections, while the others are idle.

        void CheckSwapUnderProgram(Session &session)
        {
            constexpr uint32_t UNTIL_STOPPED = 2;
            constexpr int64_t STOP = 3;

            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t failures = session.failures;
            const HelloProgram program(session.context, "socket client", SOCKET_CASE, UNTIL_STOPPED, SOCKETS);

            session.Check(program.AwaitReport() == 0, "a program could not connect");

            const ProgramStatus before = GetProgramStatus(ProgramId::NETWORK);
            const auto start = PhysicalTimer::Now();
            const bool swapped = Swap(ProgramId::NETWORK) && Swap(ProgramId::NETWORK);
            const ProgramStatus after = GetProgramStatus(ProgramId::NETWORK);

            session.Check(swapped, minstd::format(buffer, "of two swaps under a program {} succeeded and {} failed, in {} ms; the last reason given: '{}'",
                                                  after.swaps - before.swaps, after.failed_swaps - before.failed_swaps,
                                                  minstd::chrono::duration_cast<milliseconds>(PhysicalTimer::Now() - start).count(), after.last_swap_failure));
            session.Check(program.Read("gauge") != -1, "a program ended as the service was swapped");
            program.SetGauge(STOP);

            const int64_t failed = program.Finish();

            session.Check(failed == 0, minstd::format(buffer, "a program failed {} checks as the service was swapped, -1 if it didn't end", failed));

            if (session.failures == failures)
            {
                session.context << "  a program's connections were kept as the service was swapped twice\n";
            }
        }

        void CheckSocketClient(Session &session)
        {
            const minimaltcpip::network_stack::configuration configuration = {.ip_address_ = ipv4_address(TEST_NIC_LEASE_ADDRESS),
                                                                              .prefix_length_ = 24,
                                                                              .gateway_ip_address_ = ipv4_address(TEST_NIC_PEER_ADDRESS),
                                                                              .dns_server_ip_address_ = ipv4_address(TEST_NIC_PEER_ADDRESS)};
            const auto link_up = []()
            {
                return GetNetworkInterface(TEST_NIC_INTERFACE_NAME).value_or(NetworkInterface{}).link_up != 0;
            };
            const auto address_in_use = []()
            {
                return GetNetworkInterface(TEST_NIC_INTERFACE_NAME).value_or(NetworkInterface{}).ipv4.state == NETWORK_ADDRESS_IN_USE;
            };

            //  Soon after a boot the service may still be starting.

            if (session.Check(Await(link_up), "the network service didn't attach to the test NIC's driver") &&
                session.Check(ConfigureNetworkInterface(TEST_NIC_INTERFACE_NAME, configuration) == NetworkResult::SUCCESS, "tnic0 could not be configured") &&
                session.Check(Await(address_in_use), "tnic0's address never came into use"))
            {
                CheckProgram(session);
                CheckSwapUnderProgram(session);
            }

            DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME);
        }

        //  hello.bin case 26: a process that echoes frames through the rings, in the network service's place.

        class RingClient
        {
        public:
            static constexpr unsigned long SERVES = 0x1;
            static constexpr unsigned long EXPECT_BUSY = 0x2;
            static constexpr unsigned long EXPECT_DENIED = 0x4;

            RingClient(Session &session, unsigned long flags, const GrantTable &grants)
                : session_(session),
                  program_(session.context, "ring client", CASE, flags, grants)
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

                return Await([&]() { return Read("counter") >= before + 2 * ROUND; });
            }

            bool MapsOnlyTheRings() const
            {
                auto task = task::GetTaskManager().FindTask(program_.TaskId());

                if (!task.has_value())
                {
                    return false;
                }

                const task::TaskImpl &process = static_cast<task::TaskImpl &>(*task);
                const auto grants = process.FinalGrants();
                const minstd::optional<uint32_t> handle = grants ? grants->get().HandleToCall(ChannelId::TEST_NIC) : minstd::nullopt;

                if (!handle)
                {
                    return false;
                }

                const uint64_t window = USER_CHANNEL_BASE + static_cast<uint64_t>(*handle) * USER_CHANNEL_SLOT;
                const AddressSpace *space = process.UserAddressSpace();

                return (space != nullptr) && !space->IsMapped(window) && !space->IsMapped(window + CHANNEL_DATA_OFFSET) &&
                       !space->IsMapped(window + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET - 1) &&
                       space->IsMapped(window + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET) &&
                       space->IsMapped(window + CHANNEL_DATA_OFFSET + PACKET_RING_DATA_SIZE - 1);
            }

            //  Its last report, after which it exits.

            void Stop(minstd::string_view what) const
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

        constexpr ChannelGrant NIC_RINGS = {.channel_ = ChannelId::TEST_NIC, .rings_ = true, .restart_server_ = true};

        //  An exited client has the rings until it is released.

        bool AwaitFreeRings()
        {
            return Await([]() { return !RingsTaken(ChannelId::TEST_NIC); });
        }

        //  A program that serves a channel and has a NIC's rings, as a network service does.

        void CheckServingRingClient(Session &session)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t failures = session.failures;
            const RingClient client(session, RingClient::SERVES,
                                    GrantTable::Of(ChannelGrant{.channel_ = ChannelId::TEST_ECHO, .serves_ = true}, NIC_RINGS));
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
            const ChannelGrant echo = {.channel_ = ChannelId::TEST_ECHO, .rings_ = true};       //  a channel without any
            const GrantTable calls = GrantTable::Of(NIC_RINGS, echo);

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
            RingClient(session, RingClient::EXPECT_DENIED, GrantTable::Of(echo, ChannelGrant{.channel_ = ChannelId::TEST_NIC})).Stop("a client without the right to the rings had them");

            const bool swapped = Swap(ProgramId::TEST_NIC);
            const uint32_t starts = GetProgramStatus(ProgramId::TEST_NIC).starts;

            session.Check(swapped && client.Echoes() && (client.Read("public") == 1), "the ring client lost its driver in a swap");

            RestartProgram(ProgramId::TEST_NIC);

            (void)Await([&]() { return client.Read("public") != 1; });

            session.Check((client.Read("public") == 2) && client.Echoes(), "the ring client didn't attach to the new driver");

            const int64_t echoed = client.Read("counter");

            client.Stop("the ring client failed");
            session.Check(AwaitFreeRings(), "the ring client kept the rings after it exited");
            session.Check(GetProgramStatus(ProgramId::TEST_NIC).starts == starts + 1, "the driver was restarted for more than the kill");

            if (session.failures == failures)
            {
                session.context << minstd::format(buffer, "  ring client: {} frames echoed, through a swap and a kill\n", echoed);
            }

            CheckServingRingClient(session);
        }
    } // namespace netclient_test

    void CLITestNetClientCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        using namespace netclient_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        context << "\ntest netclient: a program with sockets, and one with a NIC's packet rings, through the test NIC driver\n";

        Session session{context, 0};

        DeconfigureNetworkInterface(TEST_NIC_INTERFACE_NAME); //  in case an earlier run stopped part way
        StartProgram(ProgramId::TEST_NIC);
        CheckSocketClient(session);

        StopProgram(ProgramId::NETWORK);
        session.Check(AwaitFreeRings(), "the network service kept the rings after it was stopped");
        CheckRingClient(session);
        StartProgram(ProgramId::NETWORK);
        StopProgram(ProgramId::TEST_NIC);
        session.Check(Await([]() { return GetChannel(ChannelId::TEST_NIC).Server() == 0; }), "the test NIC driver didn't stop");

        if (session.failures == 0)
        {
            context << "PASS: network client test\n";
        }
        else
        {
            context << minstd::format(buffer, "FAIL: network client test -- {} check(s) failed\n", session.failures);
        }
    }
} // namespace cli::commands
