// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The network service's requests are pure; they compile here as they are.  What it passes on goes through the system calls below.

#include "../../userland/services/network/frame_text.cpp"
#include "../../userland/services/network/interface_report.cpp"
#include "../../userland/services/network/passed_state.cpp"
#include "../../userland/services/network/socket_service.cpp"

#include <memory>

#include <single_block_memory_heap>

#include "__memory_resource/memory_heap_resource_adapter.h"

#include "fake_client_grants.h"
#include "heaps.h"
#include "record_builder.h"

namespace
{
    using minimaltcpip::ethernet_frame;
    using minimaltcpip::ipv4_address;
    using minimaltcpip::mac_address;
    using minimaltcpip::milliseconds;
    using minimaltcpip::network_activity_listener;
    using minimaltcpip::network_interface;
    using minimaltcpip::stack_key;
    using minimaltcpip::stack_time;

    constexpr uint32_t KERNEL = CHANNEL_KERNEL_CLIENT;
    constexpr uint32_t CLIENT = 7;
    constexpr uint32_t OTHER_CLIENT = 8;
    constexpr uint32_t INSTANCE = 0x1234;
    constexpr uint32_t ECHO_PORT = 7;

    const NetworkAddress OUR_ADDRESS = {.family = NETWORK_IPV4, .port = 0, .bytes = {10, 0, 0, 1}};
    const NetworkAddress PEER_ADDRESS = {.family = NETWORK_IPV4, .port = ECHO_PORT, .bytes = {10, 0, 0, 2}};
    const NetworkAddress SILENT_ADDRESS = {.family = NETWORK_IPV4, .port = ECHO_PORT, .bytes = {10, 0, 0, 99}};

    //  The stack's buffers need more alignment than the test heap gives.

    char stack_memory_buffer[32 * 1024 * 1024];
    minstd::single_block_memory_heap stack_memory_heap(stack_memory_buffer, sizeof(stack_memory_buffer), 64);
    minstd::pmr::memory_heap_resource_adapter stack_memory(stack_memory_heap);

    //  The kernel's side of program_swap.h.

    struct KeptState
    {
        static constexpr size_t PIECES = 64;

        minstd::array<minstd::array<uint8_t, PROGRAM_STATE_MAX>, PIECES> pieces_;
        minstd::array<uint64_t, PIECES> lengths_;
        size_t count_ = 0;
        size_t next_ = 0;
        size_t most_ = PIECES;

        int Keep(const void *state, uint64_t length)
        {
            if ((count_ == most_) || (length > PROGRAM_STATE_MAX))
            {
                return PROGRAM_STATE_TOO_LONG;
            }

            if (length > 0)
            {
                memcpy(pieces_[count_].data(), state, length);
                lengths_[count_++] = length;
            }

            return PROGRAM_SUCCESS;
        }

        uint64_t Length() const
        {
            uint64_t length = 0;

            for (size_t i = 0; i < count_; i++)
            {
                length += lengths_[i];
            }

            return length;
        }
    };

    KeptState kept_state;

    //  One end of a cable: what it transmits, the other receives.

    class CableEnd final : public network_interface
    {
    public:
        CableEnd(minstd::string_view name, const mac_address &address)
            : name_(name.data(), name.size()),
              address_(address)
        {
        }

        void ConnectTo(CableEnd &other)
        {
            other_ = minstd::reference_wrapper<CableEnd>(other);
        }

        const minstd::string &name() const override
        {
            return name_;
        }

        mac_address address() const override
        {
            return address_;
        }

        minstd::optional<uint32_t> mtu() const override
        {
            return 1500;
        }

        bool link_up() const override
        {
            return true;
        }

        uint32_t link_ups() const override
        {
            return 1;
        }

        void Unplug()
        {
            other_.reset();
        }

        transmit_result transmit(const ethernet_frame &frame) override
        {
            if (!other_)
            {
                return minstd::unexpected(transmit_result_code::LINK_DOWN);
            }

            CableEnd &other = other_->get();

            if (other.count_ == SLOTS)
            {
                return minstd::unexpected(transmit_result_code::FULL);
            }

            other.frames_[(other.first_ + other.count_++) % SLOTS] = frame;
            counters_.frames_sent_++;
            counters_.bytes_sent_ += frame.length();

            if (tracing_ && (traced_count_ < traced_.size()))
            {
                minimaltcpip::frame_trace &entry = traced_[traced_count_++];

                entry.outbound_ = true;
                entry.length_ = static_cast<uint16_t>(frame.length());
                entry.bytes_.clear();
                entry.bytes_.append(frame.bytes().first(minimaltcpip::frame_trace::BYTES));
            }

            return {};
        }

        receive_result receive() override
        {
            if (count_ == 0)
            {
                return minstd::unexpected(receive_result_code::EMPTY);
            }

            void *memory = stack_memory.allocate(sizeof(ethernet_frame), alignof(ethernet_frame));

            minstd::unique_ptr<ethernet_frame> frame(new (memory) ethernet_frame(frames_[first_]), stack_memory);

            first_ = (first_ + 1) % SLOTS;
            count_--;

            return minstd::move(frame);
        }

        bool wait_for_activity(minstd::chrono::microseconds) override
        {
            return false;
        }

        void set_activity_listener(network_activity_listener &) override {}
        void clear_activity_listener() override {}

        minimaltcpip::interface_counters counters() const override
        {
            return counters_;
        }

        //  What it sends only.

        bool start_trace() override
        {
            traced_count_ = 0;
            tracing_ = true;

            return true;
        }

        trace_result traced_frame(uint32_t index) const override
        {
            if (index >= traced_count_)
            {
                return minstd::unexpected(minstd::simple_success_or_failure::FAILURE);
            }

            return traced_[index];
        }

    private:
        static constexpr size_t SLOTS = 64;

        minstd::fixed_string<16> name_;
        mac_address address_;
        minstd::optional<minstd::reference_wrapper<CableEnd>> other_;
        minstd::array<ethernet_frame, SLOTS> frames_;
        size_t first_ = 0;
        size_t count_ = 0;
        minimaltcpip::interface_counters counters_ = {};
        minstd::array<minimaltcpip::frame_trace, 4> traced_;
        size_t traced_count_ = 0;
        bool tracing_ = false;
    };

    stack_time clock_now{milliseconds(1000000)};

    class TestPlatform final : public minimaltcpip::stack_platform
    {
    public:
        void lock() override {}
        void unlock() override {}
        void wait(uint32_t, const minimaltcpip::wait_condition &, milliseconds) override
        {
            FAIL("the service waited");
        }

        void wake_all(uint32_t) override {}
        void ring() override {}
        void sleep(milliseconds) override {}

        stack_time now() const override
        {
            return clock_now;
        }
    };

    TestPlatform platform;

    //  A service on a stack of its own, as a client sees it: 'data' is the channel's data area.

    struct Host
    {
        FakeClientGrants grants_;
        ScopesOfClients<NetworkRights, 4> clients_;

        using data_type = minstd::array<uint8_t, NETWORK_DATA_SIZE>;

        Host(minstd::string_view name, uint8_t number)
            : number_(number),
              device_(name, mac_address(0x02, 0, 0, 0, 0, number)),
              stack_(NewStack(number)),
              data_(dynamic_new<data_type>()),
              service_(dynamic_new<SocketService>(*stack_, INSTANCE, minstd::byte_region(*data_)))
        {
            CHECK_TRUE(service_->AddInterface(device_));
            GiveAll();
        }

        //  What every client may do but for the tests of just that.

        void GiveAll()
        {
            RecordBuilder record;

            record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_NETWORK);

            for (const minstd::string_view name : {minstd::string_view(NETWORK_SCOPE_CONNECT), minstd::string_view(NETWORK_SCOPE_LISTEN_ANY),
                                                   minstd::string_view(NETWORK_SCOPE_UDP), minstd::string_view(NETWORK_SCOPE_LOOKUP),
                                                   minstd::string_view(NETWORK_SCOPE_PING), minstd::string_view(NETWORK_SCOPE_STATUS)})
            {
                record.Attribute(name);
            }

            grants_.SetOthers(record.Entries());
        }

        static minstd::unique_ptr<network_stack> NewStack(uint8_t number)
        {
            stack_key::bytes_type bytes;

            for (size_t i = 0; i < bytes.size(); i++)
            {
                bytes[i] = static_cast<uint8_t>(number + i);
            }

            return minstd::move(*network_stack::create(stack_memory, *stack_key::from_bytes(minstd::byte_view(bytes)), platform,
                                                       {.send_ = 65536, .receive_ = 65536}));
        }

        //  What a swap's old service does, then the new one.  The old one is never heard of again, but closes nothing.

        void PassOn()
        {
            StatePasser passer;

            service_->Save(passer);
            CHECK_TRUE(passer.Finish());
        }

        bool Replace()
        {
            StateTaker taker;

            old_stacks_[swaps_] = minstd::move(stack_);
            old_services_[swaps_] = minstd::move(service_);
            swaps_++;
            stack_ = NewStack(static_cast<uint8_t>(number_ + (16 * swaps_)));
            service_ = dynamic_new<SocketService>(*stack_, static_cast<uint32_t>(INSTANCE + swaps_), minstd::byte_region(*data_));
            CHECK_TRUE(service_->AddInterface(device_));

            return service_->Restore(taker);
        }

        //  With its cable unplugged, as they close what they have.

        void ForgetOldOnes()
        {
            for (size_t i = 0; i < swaps_; i++)
            {
                old_services_[i] = minstd::unique_ptr<SocketService>();
                old_stacks_[i] = minstd::unique_ptr<network_stack>();
            }

            swaps_ = 0;
        }

        void Swap()
        {
            PassOn();
            CHECK_TRUE(Replace());
        }

        NetworkReply Ask(uint32_t client, const NetworkRequest &request, uint64_t data_length = 0)
        {
            return service_->Serve(client, clients_.Of(0, client), request, data_length);
        }

        NetworkReply Configure(uint32_t client, const NetworkConfiguration &configuration, uint32_t interface = 1)
        {
            memcpy(data_->data(), &configuration, sizeof(configuration));

            return Ask(client, {.operation = NETWORK_CONFIGURE, .interface = interface}, sizeof(configuration));
        }

        NetworkReply Send(uint32_t client, uint64_t handle, minstd::string_view text, const NetworkAddress &to = {})
        {
            memcpy(data_->data(), text.data(), text.size());

            return Ask(client, {.operation = NETWORK_SEND, .handle = handle, .address = to}, text.size());
        }

        NetworkReply Receive(uint32_t client, uint64_t handle, uint32_t length = NETWORK_DATA_SIZE)
        {
            return Ask(client, {.operation = NETWORK_RECEIVE, .handle = handle, .length = length});
        }

        int32_t State(uint32_t client, uint64_t handle)
        {
            return Ask(client, {.operation = NETWORK_STATE, .handle = handle}).result;
        }

        int32_t Close(uint32_t client, uint64_t handle)
        {
            return Ask(client, {.operation = NETWORK_CLOSE, .handle = handle}).result;
        }

        minstd::string_view Text(const NetworkReply &reply) const
        {
            return minstd::string_view(reinterpret_cast<const char *>(data_->data()), reply.length);
        }

        //  The 'index'th of the reports in the data area.

        template <typename Report>
        Report ReportAt(size_t index = 0) const
        {
            Report report;

            memcpy(&report, data_->data() + index * sizeof(report), sizeof(report));

            return report;
        }

        NetworkIpv6Status Ipv6Status()
        {
            CHECK_EQUAL(sizeof(NetworkIpv6Status), Ask(CLIENT, {.operation = NETWORK_IPV6_STATUS, .interface = 1}).length);

            return ReportAt<NetworkIpv6Status>();
        }

        uint64_t Counter(minstd::string_view name)
        {
            const NetworkReply reply = Ask(CLIENT, {.operation = NETWORK_COUNTERS});

            for (size_t i = 0; i < reply.length / sizeof(NetworkCounter); i++)
            {
                const NetworkCounter counter = ReportAt<NetworkCounter>(i);

                if (minstd::string_view(counter.name) == name)
                {
                    return counter.value;
                }
            }

            FAIL("no such counter");

            return 0;
        }

        //  A set with a bit for each client told, by its low bits.

        uint32_t Told()
        {
            uint32_t told = 0;

            service_->TakeEvents([&](uint32_t client)
                                 {
                                     CHECK_EQUAL(0U, told & (1U << client));
                                     told |= 1U << client;
                                 });

            return told;
        }

        const uint8_t number_;
        CableEnd device_;
        minstd::array<minstd::unique_ptr<network_stack>, 8> old_stacks_;
        minstd::array<minstd::unique_ptr<SocketService>, 8> old_services_;
        size_t swaps_ = 0;
        minstd::unique_ptr<network_stack> stack_;
        minstd::unique_ptr<data_type> data_;
        minstd::unique_ptr<SocketService> service_;     //  before the stack goes
    };

    //  Two hosts on one cable, each with its address in use.

    struct Network
    {
        Network()
            : ours_("ours", 1),
              peer_("peer", 2)
        {
            ours_.device_.ConnectTo(peer_.device_);
            peer_.device_.ConnectTo(ours_.device_);

            CHECK_EQUAL(NETWORK_SUCCESS, ours_.Configure(KERNEL, Static(OUR_ADDRESS)).result);
            CHECK_EQUAL(NETWORK_SUCCESS, peer_.Configure(KERNEL, Static(PEER_ADDRESS)).result);
            Run(milliseconds(10000));
            (void)ours_.Told();
            (void)peer_.Told();
        }

        ~Network()
        {
            ours_.device_.Unplug();
            peer_.device_.Unplug();
        }

        static NetworkConfiguration Static(const NetworkAddress &address)
        {
            NetworkConfiguration configuration = {.family = NETWORK_IPV4, .mode = NETWORK_STATIC, .prefix_length = 24, .address = {}, .gateway = {}, .dns_server = {}};

            memcpy(configuration.address, address.bytes, sizeof(configuration.address));

            return configuration;
        }

        void Run(milliseconds time = milliseconds(100))
        {
            constexpr milliseconds STEP(5);

            for (milliseconds passed(0); passed < time; passed += STEP)
            {
                ours_.stack_->run_once();
                peer_.stack_->run_once();
                clock_now += STEP;
            }
        }

        //  A connection from 'client' here to a listener of the peer's kernel: this end's handle, then the peer's.

        struct Connection
        {
            uint64_t ours_;
            uint64_t peers_;
        };

        Connection Connect(uint32_t client, uint64_t listener)
        {
            const NetworkReply opened = ours_.Ask(client, {.operation = NETWORK_CONNECT, .address = PEER_ADDRESS});

            CHECK_EQUAL(NETWORK_SUCCESS, opened.result);
            CHECK_EQUAL(NETWORK_WOULD_BLOCK, ours_.State(client, opened.handle));
            Run();
            CHECK_EQUAL(NETWORK_SUCCESS, ours_.State(client, opened.handle));

            const NetworkReply accepted = peer_.Ask(KERNEL, {.operation = NETWORK_ACCEPT, .handle = listener});

            CHECK_EQUAL(NETWORK_SUCCESS, accepted.result);
            MEMCMP_EQUAL(OUR_ADDRESS.bytes, accepted.address.bytes, sizeof(OUR_ADDRESS.bytes));

            return Connection{.ours_ = opened.handle, .peers_ = accepted.handle};
        }

        uint64_t PeerListens()
        {
            const NetworkReply listening = peer_.Ask(KERNEL, {.operation = NETWORK_LISTEN, .address = PEER_ADDRESS});

            CHECK_EQUAL(NETWORK_SUCCESS, listening.result);

            return listening.handle;
        }

        Host ours_;
        Host peer_;
    };

} // namespace

extern "C"
{
    int sc_ProgramPassState(const void *state, uint64_t length)
    {
        kept_state.count_ = 0;
        kept_state.next_ = 0;
        return kept_state.Keep(state, length);
    }

    int sc_ProgramPassMoreState(const void *state, uint64_t length)
    {
        return kept_state.Keep(state, length);
    }

    int sc_ProgramTakeState(void *state, uint64_t capacity, uint64_t *length)
    {
        *length = (kept_state.next_ < kept_state.count_) ? kept_state.lengths_[kept_state.next_] : 0;

        if (*length > capacity)
        {
            return PROGRAM_STATE_TOO_LONG;
        }

        if (*length > 0)
        {
            memcpy(state, kept_state.pieces_[kept_state.next_++].data(), *length);
        }

        return PROGRAM_SUCCESS;
    }
}

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(NetworkServiceInterfaceTests)
    {};

    TEST_GROUP(NetworkServiceReportTests)
    {};

    TEST_GROUP(NetworkServiceConnectionTests)
    {};

    TEST_GROUP(NetworkServiceDatagramTests)
    {};

    TEST_GROUP(NetworkServiceHandleTests)
    {};

    TEST_GROUP(NetworkServiceSwapTests)
    {
        void setup() override
        {
            kept_state.count_ = 0;
            kept_state.next_ = 0;
            kept_state.most_ = KeptState::PIECES;
        }
    };
#pragma GCC diagnostic pop

    TEST(NetworkServiceInterfaceTests, DescribesAnInterfaceAndItsAddress)
    {
        auto network = dynamic_new<Network>();
        const NetworkReply reply = network->ours_.Ask(CLIENT, {.operation = NETWORK_INTERFACE, .interface = 1});
        NetworkInterface description;

        CHECK_EQUAL(NETWORK_SUCCESS, reply.result);
        CHECK_EQUAL(sizeof(description), reply.length);
        memcpy(&description, network->ours_.data_->data(), sizeof(description));

        STRCMP_EQUAL("ours", description.name);
        CHECK_EQUAL(1U, description.link_up);
        CHECK_EQUAL(1500U, description.mtu);
        CHECK_EQUAL(1, description.mac[5]);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_ADDRESS_IN_USE), description.ipv4.state);
        CHECK_EQUAL(24U, description.ipv4.prefix_length);
        MEMCMP_EQUAL(OUR_ADDRESS.bytes, description.ipv4.bytes, sizeof(description.ipv4.bytes));
        CHECK_EQUAL(0U, description.ipv6_count);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_STATIC), description.ipv4_mode);
        CHECK_TRUE(description.frames_sent > 0);
        CHECK_TRUE(description.bytes_sent >= description.frames_sent * 42);

        CHECK_EQUAL(NETWORK_NO_SUCH_INTERFACE, network->ours_.Ask(CLIENT, {.operation = NETWORK_INTERFACE, .interface = 0}).result);
        CHECK_EQUAL(NETWORK_NO_SUCH_INTERFACE, network->ours_.Ask(CLIENT, {.operation = NETWORK_INTERFACE, .interface = 2}).result);
    }

    TEST(NetworkServiceInterfaceTests, OnlyTheKernelConfigures)
    {
        auto network = dynamic_new<Network>();
        Host &host = network->ours_;

        CHECK_EQUAL(NETWORK_NOT_PERMITTED, host.Configure(CLIENT, Network::Static(OUR_ADDRESS)).result);
        CHECK_EQUAL(NETWORK_NO_SUCH_INTERFACE, host.Configure(KERNEL, Network::Static(OUR_ADDRESS), 2).result);
        CHECK_EQUAL(NETWORK_BAD_REQUEST, host.Ask(KERNEL, {.operation = NETWORK_CONFIGURE, .interface = 1}, 1).result);
        CHECK_EQUAL(NETWORK_BAD_REQUEST, host.Configure(KERNEL, {.family = 5, .mode = NETWORK_OFF}).result);
        CHECK_EQUAL(NETWORK_BAD_REQUEST, host.Configure(KERNEL, {.family = NETWORK_IPV4, .mode = 3}).result);
    }

    TEST(NetworkServiceInterfaceTests, SaysWhatIsWrongWithAConfiguration)
    {
        auto network = dynamic_new<Network>();
        Host &host = network->ours_;
        NetworkConfiguration wrong = Network::Static(OUR_ADDRESS);

        wrong.prefix_length = 33;
        CHECK_EQUAL(NETWORK_BAD_PREFIX, host.Configure(KERNEL, wrong).result);

        wrong = Network::Static(OUR_ADDRESS);
        wrong.address[0] = 224;
        CHECK_EQUAL(NETWORK_BAD_ADDRESS, host.Configure(KERNEL, wrong).result);

        wrong = Network::Static(OUR_ADDRESS);
        memset(wrong.gateway, 255, 4);
        CHECK_EQUAL(NETWORK_BAD_GATEWAY, host.Configure(KERNEL, wrong).result);

        wrong = Network::Static(OUR_ADDRESS);
        memset(wrong.dns_server, 255, 4);
        CHECK_EQUAL(NETWORK_BAD_DNS_SERVER, host.Configure(KERNEL, wrong).result);
    }

    TEST(NetworkServiceInterfaceTests, TheSameSecretGivesTheSameIpv6Address)
    {
        auto network = dynamic_new<Network>();
        Host &host = network->ours_;
        NetworkConfiguration wanted = {.family = NETWORK_IPV6, .mode = NETWORK_AUTOMATIC};
        NetworkIpv6Status found[3];

        for (size_t i = 0; i < 3; i++)
        {
            memset(wanted.identifier_secret, (i < 2) ? 0x5A : 0, sizeof(wanted.identifier_secret));
            CHECK_EQUAL(NETWORK_SUCCESS, host.Configure(KERNEL, wanted).result);
            network->Run(milliseconds(3000));
            found[i] = host.Ipv6Status();
            CHECK_EQUAL(1U, found[i].address_count);
            CHECK_EQUAL(NETWORK_SUCCESS, host.Configure(KERNEL, {.family = NETWORK_IPV6, .mode = NETWORK_OFF}).result);
        }

        MEMCMP_EQUAL(found[0].addresses[0].bytes, found[1].addresses[0].bytes, 16);
        CHECK_TRUE(memcmp(found[0].addresses[0].bytes, found[2].addresses[0].bytes, 16) != 0);
    }

    TEST(NetworkServiceInterfaceTests, AnAutomaticIpv6InterfaceMayHaveAFixedAddressToo)
    {
        auto network = dynamic_new<Network>();
        Host &host = network->ours_;

        CHECK_EQUAL(NETWORK_SUCCESS, host.Configure(KERNEL, {.family = NETWORK_IPV6, .mode = NETWORK_AUTOMATIC, .prefix_length = 64, .address = {0xFD, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9}}).result);
        network->Run(milliseconds(3000));

        const NetworkIpv6Status status = host.Ipv6Status();

        CHECK_EQUAL(2U, status.address_count);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_REACH_GLOBAL), status.reach);

        const NetworkIpv6Address &fixed = status.addresses[(status.addresses[0].source == NETWORK_SOURCE_STATIC) ? 0 : 1];

        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_SOURCE_STATIC), fixed.source);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_ADDRESS_IN_USE), fixed.state);
        CHECK_EQUAL(0xFD, fixed.bytes[0]);
        CHECK_EQUAL(9, fixed.bytes[15]);
        CHECK_TRUE(fixed.valid_until == NETWORK_NEVER);
    }

    TEST(NetworkServiceReportTests, DhcpIsReportedWhileItRuns)
    {
        auto network = dynamic_new<Network>();
        Host &host = network->ours_;
        const NetworkRequest dhcp = {.operation = NETWORK_DHCP, .interface = 1};

        CHECK_EQUAL(NETWORK_NOT_FOUND, host.Ask(CLIENT, dhcp).result);
        CHECK_EQUAL(NETWORK_SUCCESS, host.Configure(KERNEL, {.family = NETWORK_IPV4, .mode = NETWORK_AUTOMATIC}).result);
        network->Run(milliseconds(5000));

        const NetworkReply reply = host.Ask(CLIENT, dhcp);
        const NetworkDhcp status = host.ReportAt<NetworkDhcp>();

        CHECK_EQUAL(NETWORK_SUCCESS, reply.result);
        CHECK_EQUAL(sizeof(status), reply.length);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_DHCP_SELECTING), status.state);
        CHECK_TRUE(status.discovers > 0);
        CHECK_EQUAL(0U, status.leases);

        (void)host.Ask(CLIENT, {.operation = NETWORK_INTERFACE, .interface = 1});
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_AUTOMATIC), host.ReportAt<NetworkInterface>().ipv4_mode);

        CHECK_EQUAL(NETWORK_SUCCESS, host.Configure(KERNEL, {.family = NETWORK_IPV4, .mode = NETWORK_OFF}).result);
        network->Run();
        CHECK_EQUAL(NETWORK_NOT_FOUND, host.Ask(CLIENT, dhcp).result);
        (void)host.Ask(CLIENT, {.operation = NETWORK_INTERFACE, .interface = 1});
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_OFF), host.ReportAt<NetworkInterface>().ipv4_mode);
    }

    TEST(NetworkServiceReportTests, ALeaseIsReportedWithItsTimes)
    {
        minimaltcpip::dhcp_status status = {};

        status.state_ = minimaltcpip::dhcp_client::client_state::BOUND;
        status.lease_.ip_address_ = ipv4_address(10, 1, 2, 3);
        status.lease_.prefix_length_ = 20;
        status.lease_.gateway_ip_address_ = ipv4_address(10, 1, 0, 1);
        status.lease_.dns_server_ip_address_ = ipv4_address(10, 1, 0, 2);
        status.lease_.server_ = ipv4_address(10, 1, 0, 3);
        status.lease_.lease_seconds_ = 3600;
        status.lease_.acquired_ = stack_time(milliseconds(1000));
        status.lease_.renew_ = stack_time(milliseconds(1801000));
        status.lease_.rebind_ = stack_time(milliseconds(3151000));
        status.lease_.expires_ = minimaltcpip::NO_DEADLINE;

        const NetworkDhcp report = ReportOf(status);

        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_DHCP_BOUND), report.state);
        CHECK_EQUAL(3, report.address[3]);
        CHECK_EQUAL(20U, report.prefix_length);
        CHECK_EQUAL(1, report.gateway[3]);
        CHECK_EQUAL(2, report.dns_server[3]);
        CHECK_EQUAL(3, report.server[3]);
        CHECK_EQUAL(3600U, report.lease_seconds);
        CHECK_TRUE(report.acquired == 1000);
        CHECK_TRUE(report.renew == 1801000);
        CHECK_TRUE(report.rebind == 3151000);
        CHECK_TRUE(report.expires == NETWORK_NEVER);
    }

    TEST(NetworkServiceReportTests, ListsNeighboursOfBothFamilies)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkConfiguration automatic = {.family = NETWORK_IPV6, .mode = NETWORK_AUTOMATIC};

        CHECK_EQUAL(NETWORK_SUCCESS, ours.Configure(KERNEL, automatic).result);
        CHECK_EQUAL(NETWORK_SUCCESS, network->peer_.Configure(KERNEL, automatic).result);
        network->Run(milliseconds(3000));

        NetworkAddress peer_ipv6 = {.family = NETWORK_IPV6, .port = 0, .bytes = {}};

        memcpy(peer_ipv6.bytes, network->peer_.Ipv6Status().addresses[0].bytes, sizeof(peer_ipv6.bytes));

        for (const NetworkAddress &address : {PEER_ADDRESS, SILENT_ADDRESS, peer_ipv6})
        {
            CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(CLIENT, {.operation = NETWORK_PING, .interface = 1, .address = address, .length = 8, .timeout_ms = 1000}).result);
        }

        network->Run();

        const NetworkReply reply = ours.Ask(CLIENT, {.operation = NETWORK_NEIGHBOURS, .interface = 1});
        uint32_t found = 0;

        CHECK_EQUAL(NETWORK_SUCCESS, reply.result);

        for (size_t i = 0; i < reply.length / sizeof(NetworkNeighbour); i++)
        {
            const NetworkNeighbour neighbour = ours.ReportAt<NetworkNeighbour>(i);

            if (memcmp(neighbour.address.bytes, SILENT_ADDRESS.bytes, 16) == 0)
            {
                CHECK_EQUAL(static_cast<uint32_t>(NETWORK_NEIGHBOUR_RESOLVING), neighbour.state);
                found |= 1;
            }
            else
            {
                CHECK_EQUAL(static_cast<uint32_t>(NETWORK_NEIGHBOUR_REACHABLE), neighbour.state);
                CHECK_EQUAL(2, neighbour.mac[5]);
                found |= (neighbour.address.family == NETWORK_IPV6) ? 4 : 2;
            }
        }

        CHECK_EQUAL(7U, found);
    }

    TEST(NetworkServiceReportTests, NamesEveryCounter)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkReply reply = ours.Ask(CLIENT, {.operation = NETWORK_COUNTERS});

        CHECK_EQUAL(static_cast<size_t>(network_stack::counter::COUNT) * sizeof(NetworkCounter), reply.length);

        for (size_t i = 0; i < static_cast<size_t>(network_stack::counter::COUNT); i++)
        {
            const minstd::string_view name = network_stack::to_string(static_cast<network_stack::counter>(i));

            CHECK_TRUE((name.size() > 0) && (name.size() < NETWORK_COUNTER_NAME_LENGTH));
            CHECK_TRUE(ours.Counter(name) == ours.stack_->count(static_cast<network_stack::counter>(i)));
        }
    }

    TEST(NetworkServiceReportTests, DescribesTracedFramesForTheKernel)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkRequest first = {.operation = NETWORK_TRACED, .interface = 1, .sequence = 0};

        CHECK_EQUAL(NETWORK_NOT_PERMITTED, ours.Ask(CLIENT, {.operation = NETWORK_TRACE, .interface = 1}).result);
        CHECK_EQUAL(NETWORK_NOT_PERMITTED, ours.Ask(CLIENT, first).result);
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(KERNEL, {.operation = NETWORK_TRACE, .interface = 1}).result);
        CHECK_EQUAL(NETWORK_NOT_FOUND, ours.Ask(KERNEL, first).result);

        (void)ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = PEER_ADDRESS, .length = 56, .timeout_ms = 1000, .sequence = 5});
        network->Run();

        const minstd::string_view expected = "out 02:00:00:00:00:01 > 02:00:00:00:00:02, 98 bytes: IPv4 10.0.0.1 > 10.0.0.2, ttl 64, length 84, ICMP type 8 code 0 id ";
        bool found = false;

        for (uint32_t i = 0; i < 4; i++)
        {
            const NetworkReply reply = ours.Ask(KERNEL, {.operation = NETWORK_TRACED, .interface = 1, .sequence = i});

            found |= (reply.result == NETWORK_SUCCESS) && (ours.Text(reply).substr(0, expected.size()) == expected);
        }

        CHECK_TRUE(found);
    }

    TEST(NetworkServiceReportTests, DescribesFramesThatMakeNoSense)
    {
        const struct
        {
            minstd::array<uint8_t, 24> bytes_;
            uint16_t length_;
            const char *expected_;
        } cases[] = {
            {{2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x08, 0x00, 0x15}, 60, "in  02:00:00:00:00:02 > 02:00:00:00:00:01, 60 bytes: IPv4, malformed: "},
            {{2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x86, 0xDD, 0x15}, 60, "in  02:00:00:00:00:02 > 02:00:00:00:00:01, 60 bytes: IPv6, malformed: "},
            {{2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x08, 0x06, 0x15}, 60, "in  02:00:00:00:00:02 > 02:00:00:00:00:01, 60 bytes: ARP, malformed: "},
            {{2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x12, 0x34, 0x15}, 60, "in  02:00:00:00:00:02 > 02:00:00:00:00:01, 60 bytes: ethertype 0x1234"},
            {{2, 0, 0, 0}, 4, "in  4 bytes: Ethernet, "},
        };

        for (const auto &each : cases)
        {
            minimaltcpip::frame_trace frame;

            frame.outbound_ = false;
            frame.length_ = each.length_;
            frame.bytes_.append(minstd::byte_view(each.bytes_.data(), minstd::min<size_t>(each.bytes_.size(), each.length_)));

            const FrameText text = DescribeFrame(frame);

            STRNCMP_EQUAL(each.expected_, text.c_str(), minstd::string_view(each.expected_).size());
        }
    }

    TEST(NetworkServiceInterfaceTests, TheKernelIsToldWhenAnAddressChanges)
    {
        auto network = dynamic_new<Network>();
        Host &host = network->ours_;

        CHECK_EQUAL(0U, host.Told());
        CHECK_EQUAL(NETWORK_SUCCESS, host.Configure(KERNEL, {.family = NETWORK_IPV6, .mode = NETWORK_AUTOMATIC}).result);
        network->Run(milliseconds(3000));
        CHECK_EQUAL(1U << KERNEL, host.Told());

        (void)host.Ask(KERNEL, {.operation = NETWORK_INTERFACE, .interface = 1});

        NetworkInterface description;

        memcpy(&description, host.data_->data(), sizeof(description));
        CHECK_EQUAL(1U, description.ipv6_count);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_ADDRESS_IN_USE), description.ipv6[0].state);
        CHECK_EQUAL(0xFE, description.ipv6[0].bytes[0]);

        host.service_->InterfaceChanged();
        CHECK_EQUAL(1U << KERNEL, host.Told());
        CHECK_EQUAL(0U, host.Told());
    }

    TEST(NetworkServiceConnectionTests, CarriesBytesBothWaysAndEnds)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        Host &peer = network->peer_;
        const uint64_t listener = network->PeerListens();

        CHECK_EQUAL(NETWORK_WOULD_BLOCK, peer.Ask(KERNEL, {.operation = NETWORK_ACCEPT, .handle = listener}).result);

        const Network::Connection connection = network->Connect(CLIENT, listener);

        CHECK_EQUAL(NETWORK_WOULD_BLOCK, peer.Receive(KERNEL, connection.peers_).result);
        CHECK_EQUAL(5U, ours.Send(CLIENT, connection.ours_, "hello").size);
        network->Run();
        CHECK_TRUE(peer.Text(peer.Receive(KERNEL, connection.peers_)) == "hello");
        CHECK_EQUAL(7U, peer.Send(KERNEL, connection.peers_, "goodbye").size);
        CHECK_EQUAL(NETWORK_SUCCESS, peer.Ask(KERNEL, {.operation = NETWORK_SHUTDOWN, .handle = connection.peers_}).result);
        network->Run();
        CHECK_TRUE(ours.Text(ours.Receive(CLIENT, connection.ours_)) == "goodbye");
        CHECK_EQUAL(NETWORK_ENDED, ours.Receive(CLIENT, connection.ours_).result);
        CHECK_EQUAL(NETWORK_SUCCESS, ours.State(CLIENT, connection.ours_));

        CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(CLIENT, {.operation = NETWORK_SHUTDOWN, .handle = connection.ours_}).result);
        network->Run();
        CHECK_EQUAL(NETWORK_ENDED, ours.State(CLIENT, connection.ours_));
        CHECK_EQUAL(NETWORK_ENDED, peer.State(KERNEL, connection.peers_));
    }

    //  The library gives what it has in pieces of its own size, and frees one at the next.

    TEST(NetworkServiceConnectionTests, ReceivesInWhateverLengthsTheClientAsksFor)
    {
        constexpr size_t TOTAL = 60000;

        auto network = dynamic_new<Network>();
        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());
        const uint32_t lengths[] = {1, 7, 5000, 20000, NETWORK_DATA_SIZE};
        size_t sent = 0;
        size_t received = 0;
        size_t wrong = 0;

        for (uint32_t round = 0; (received < TOTAL) && (round < 10000); round++)
        {
            const size_t length = minstd::min<size_t>(3000, TOTAL - sent);

            for (size_t i = 0; i < length; i++)
            {
                (*network->ours_.data_)[i] = static_cast<uint8_t>((sent + i) * 31 / 7);
            }

            sent += network->ours_.Ask(CLIENT, {.operation = NETWORK_SEND, .handle = connection.ours_}, length).size;
            network->Run(milliseconds(10));

            const uint32_t wanted = lengths[round % 5];
            const NetworkReply reply = network->peer_.Receive(KERNEL, connection.peers_, wanted);

            CHECK_TRUE((reply.result == NETWORK_SUCCESS) || (reply.result == NETWORK_WOULD_BLOCK));
            CHECK_TRUE(reply.length <= wanted);

            for (size_t i = 0; i < reply.length; i++)
            {
                wrong += ((*network->peer_.data_)[i] == static_cast<uint8_t>((received + i) * 31 / 7)) ? 0 : 1;
            }

            received += reply.length;
        }

        CHECK_EQUAL(TOTAL, received);
        CHECK_EQUAL(0U, wrong);
    }

    TEST(NetworkServiceConnectionTests, AFullConnectionBlocksUntilThePeerReads)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());
        NetworkReply last = {};

        for (uint32_t i = 0; (i < 100) && (last.result == NETWORK_SUCCESS); i++)
        {
            last = ours.Ask(CLIENT, {.operation = NETWORK_SEND, .handle = connection.ours_}, 8192);
            network->Run();
        }

        CHECK_EQUAL(NETWORK_WOULD_BLOCK, last.result);
        (void)ours.Told();

        while (network->peer_.Receive(KERNEL, connection.peers_).result == NETWORK_SUCCESS)
        {
            network->Run();
        }

        CHECK_EQUAL(1U << CLIENT, ours.Told());

        const NetworkReply events = ours.Ask(CLIENT, {.operation = NETWORK_EVENTS});
        NetworkEvent event;

        CHECK_EQUAL(sizeof(event), events.length);
        memcpy(&event, ours.data_->data(), sizeof(event));
        CHECK_EQUAL(connection.ours_, event.handle);
        CHECK_TRUE((event.events & NETWORK_WRITABLE) != 0);
        CHECK_EQUAL(0U, ours.Ask(CLIENT, {.operation = NETWORK_EVENTS}).length);
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Send(CLIENT, connection.ours_, "more").result);
    }

    TEST(NetworkServiceConnectionTests, TellsWhyAConnectionEnded)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkReply refused = ours.Ask(CLIENT, {.operation = NETWORK_CONNECT, .address = PEER_ADDRESS});

        network->Run();
        CHECK_EQUAL(NETWORK_REFUSED, ours.State(CLIENT, refused.handle));
        CHECK_EQUAL(NETWORK_REFUSED, ours.Receive(CLIENT, refused.handle).result);
        CHECK_EQUAL(NETWORK_REFUSED, ours.Send(CLIENT, refused.handle, "x").result);

        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());

        CHECK_EQUAL(NETWORK_SUCCESS, network->peer_.Ask(KERNEL, {.operation = NETWORK_ABORT, .handle = connection.peers_}).result);
        network->Run();
        CHECK_EQUAL(NETWORK_RESET, ours.State(CLIENT, connection.ours_));
        CHECK_EQUAL(NETWORK_CLOSED, network->peer_.State(KERNEL, connection.peers_));
    }

    TEST(NetworkServiceDatagramTests, CarriesDatagramsWithTheirAddresses)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        Host &peer = network->peer_;
        const NetworkReply server = peer.Ask(KERNEL, {.operation = NETWORK_OPEN_UDP, .address = PEER_ADDRESS});
        const NetworkReply socket = ours.Ask(CLIENT, {.operation = NETWORK_OPEN_UDP});

        CHECK_EQUAL(ECHO_PORT, server.address.port);
        CHECK_TRUE(socket.address.port >= 49152);
        CHECK_EQUAL(NETWORK_WOULD_BLOCK, peer.Receive(KERNEL, server.handle).result);
        CHECK_EQUAL(8U, ours.Send(CLIENT, socket.handle, "datagram", PEER_ADDRESS).size);
        network->Run();
        CHECK_TRUE((peer.Told() & (1U << KERNEL)) != 0);

        const NetworkReply received = peer.Receive(KERNEL, server.handle, 4);

        CHECK_TRUE(peer.Text(received) == "data");
        CHECK_EQUAL(8U, received.size);
        CHECK_EQUAL(socket.address.port, received.address.port);
        MEMCMP_EQUAL(OUR_ADDRESS.bytes, received.address.bytes, sizeof(OUR_ADDRESS.bytes));

        CHECK_EQUAL(NETWORK_SUCCESS, peer.Send(KERNEL, server.handle, "", received.address).result);
        network->Run();
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Receive(CLIENT, socket.handle).result);
    }

    TEST(NetworkServiceDatagramTests, ReportsAPortNobodyHas)
    {
        auto network = dynamic_new<Network>();
        const NetworkReply socket = network->ours_.Ask(CLIENT, {.operation = NETWORK_OPEN_UDP});

        (void)network->ours_.Send(CLIENT, socket.handle, "x", PEER_ADDRESS);
        network->Run();

        const NetworkReply error = network->ours_.Receive(CLIENT, socket.handle);

        CHECK_EQUAL(NETWORK_UNREACHABLE, error.result);
        CHECK_EQUAL(ECHO_PORT, error.address.port);
        CHECK_EQUAL(NETWORK_WOULD_BLOCK, network->ours_.Receive(CLIENT, socket.handle).result);
    }

    TEST(NetworkServiceDatagramTests, PingsAHost)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkReply ping = ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = PEER_ADDRESS, .length = 56, .timeout_ms = 1000, .sequence = 1});
        const NetworkReply silent = ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = SILENT_ADDRESS, .length = 56, .timeout_ms = 1000, .sequence = 1});

        CHECK_EQUAL(NETWORK_WOULD_BLOCK, ours.State(CLIENT, ping.handle));
        network->Run();

        const NetworkReply answered = ours.Ask(CLIENT, {.operation = NETWORK_STATE, .handle = ping.handle});

        CHECK_EQUAL(NETWORK_SUCCESS, answered.result);
        MEMCMP_EQUAL(PEER_ADDRESS.bytes, answered.address.bytes, sizeof(PEER_ADDRESS.bytes));
        CHECK_EQUAL(NETWORK_WOULD_BLOCK, ours.State(CLIENT, silent.handle));
        network->Run(milliseconds(4000));
        CHECK_EQUAL(NETWORK_TIMED_OUT, ours.State(CLIENT, silent.handle));
    }

    TEST(NetworkServiceDatagramTests, APingToAHostThatDoesNotAnswerArpEndsBeforeItsTimeout)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkReply ping = ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = SILENT_ADDRESS, .length = 56, .timeout_ms = 60000, .sequence = 1});

        network->Run(milliseconds(10000));
        CHECK_EQUAL(NETWORK_UNRESOLVED, ours.State(CLIENT, ping.handle));
    }

    TEST(NetworkServiceDatagramTests, ALookupThatNeedsNoServerIsDoneAtOnce)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        NetworkRequest request = {.operation = NETWORK_LOOKUP, .name_length = 9, .name = "localhost"};
        const NetworkReply local = ours.Ask(CLIENT, request);
        const NetworkReply state = ours.Ask(CLIENT, {.operation = NETWORK_STATE, .handle = local.handle});
        NetworkAddress address;

        CHECK_EQUAL(NETWORK_SUCCESS, state.result);
        CHECK_EQUAL(sizeof(address), state.length);
        CHECK_EQUAL(0U, state.size);
        memcpy(&address, ours.data_->data(), sizeof(address));
        CHECK_EQUAL(127, address.bytes[0]);

        request.name[0] = 'x';
        CHECK_EQUAL(NETWORK_NO_SERVER, ours.State(CLIENT, ours.Ask(CLIENT, request).handle));
    }

    TEST(NetworkServiceHandleTests, AreGoodForTheirClientAndKindOnly)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const uint64_t socket = ours.Ask(CLIENT, {.operation = NETWORK_OPEN_UDP}).handle;

        CHECK_EQUAL(NETWORK_BAD_HANDLE, ours.State(OTHER_CLIENT, socket));
        CHECK_EQUAL(NETWORK_BAD_HANDLE, ours.Close(KERNEL, socket));
        CHECK_EQUAL(NETWORK_STALE_HANDLE, ours.State(CLIENT, socket ^ (1ULL << 32)));
        CHECK_EQUAL(NETWORK_BAD_HANDLE, ours.Ask(CLIENT, {.operation = NETWORK_ACCEPT, .handle = socket}).result);
        CHECK_EQUAL(NETWORK_BAD_HANDLE, ours.Ask(CLIENT, {.operation = NETWORK_SHUTDOWN, .handle = socket}).result);
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Close(CLIENT, socket));
        CHECK_EQUAL(NETWORK_BAD_HANDLE, ours.Close(CLIENT, socket));
    }

    TEST(NetworkServiceHandleTests, NoClientGetsMoreThanHalfOfAKind)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        constexpr uint32_t SOCKETS = minimaltcpip::network_stack_limits::MAX_UDP_SOCKETS;

        const auto open_all = [&](uint32_t client)
        {
            uint32_t opened = 0;

            while ((opened <= SOCKETS) && (ours.Ask(client, {.operation = NETWORK_OPEN_UDP}).result == NETWORK_SUCCESS))
            {
                opened++;
            }

            return opened;
        };

        CHECK_EQUAL(SOCKETS / 2, open_all(CLIENT));
        CHECK_EQUAL(SOCKETS / 2, open_all(OTHER_CLIENT));
        CHECK_EQUAL(0U, open_all(KERNEL));

        ours.service_->ClientExited(CLIENT);
        CHECK_EQUAL(SOCKETS / 2, open_all(KERNEL));
    }

    TEST(NetworkServiceHandleTests, AClientWithoutTheRightOrThatHasExitedOpensNothing)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkRequest requests[] = {{.operation = NETWORK_CONNECT, .address = PEER_ADDRESS},
                                           {.operation = NETWORK_LISTEN, .address = PEER_ADDRESS},
                                           {.operation = NETWORK_OPEN_UDP},
                                           {.operation = NETWORK_PING, .address = PEER_ADDRESS, .length = 56, .timeout_ms = 1000},
                                           {.operation = NETWORK_COUNTERS}};
        RecordBuilder nothing;

        nothing.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_NETWORK);
        ours.grants_.Set(CLIENT, nothing.Entries());
        ours.grants_.Exit(OTHER_CLIENT);

        for (const NetworkRequest &request : requests)
        {
            CHECK_EQUAL(NETWORK_NOT_PERMITTED, ours.Ask(CLIENT, request).result);
            CHECK_EQUAL(NETWORK_NOT_PERMITTED, ours.Ask(OTHER_CLIENT, request).result);
            CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(OTHER_CLIENT + 1, request).result);
        }
    }

    TEST(NetworkServiceHandleTests, BadRequestsAreRefused)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkAddress no_family = {.family = 0, .port = 1, .bytes = {}};
        const NetworkAddress no_port = {.family = NETWORK_IPV4, .port = 0, .bytes = {10, 0, 0, 2}};

        const struct
        {
            NetworkRequest request_;
            uint64_t data_length_;
            int32_t expected_;
        } cases[] = {
            {{.operation = 0}, 0, NETWORK_STALE_HANDLE},
            {{.operation = NETWORK_OPEN_UDP, .flags = 0x80}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_OPEN_UDP, .length = NETWORK_DATA_SIZE + 1}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_OPEN_UDP}, NETWORK_DATA_SIZE + 1, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_OPEN_UDP, .address = {.family = 0, .port = 65536, .bytes = {}}}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_OPEN_UDP, .interface = 9}, 0, NETWORK_NO_SUCH_INTERFACE},
            {{.operation = NETWORK_LOOKUP, .name_length = NETWORK_NAME_MAX + 1}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_CONNECT, .address = no_family}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_CONNECT, .address = no_port}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_CONNECT, .address = {.family = NETWORK_IPV4, .port = 1, .bytes = {10, 0, 0, 1}}}, 0, NETWORK_BAD_ADDRESS},
            {{.operation = NETWORK_CONNECT, .address = {.family = NETWORK_IPV4, .port = 1, .bytes = {8, 8, 8, 8}}}, 0, NETWORK_NO_ROUTE},
            {{.operation = NETWORK_LISTEN}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_PING, .address = PEER_ADDRESS, .length = NETWORK_PING_MAX + 1, .timeout_ms = 1}, 0, NETWORK_TOO_LONG},
            {{.operation = NETWORK_PING, .address = PEER_ADDRESS, .timeout_ms = 0}, 0, NETWORK_BAD_REQUEST},
            {{.operation = NETWORK_PING, .address = PEER_ADDRESS, .timeout_ms = 1, .sequence = 65536}, 0, NETWORK_BAD_REQUEST},
        };

        for (const auto &each : cases)
        {
            CHECK_EQUAL(each.expected_, ours.Ask(CLIENT, each.request_, each.data_length_).result);
        }

        const uint64_t socket = ours.Ask(CLIENT, {.operation = NETWORK_OPEN_UDP}).handle;

        CHECK_EQUAL(NETWORK_BAD_REQUEST, ours.Ask(CLIENT, {.operation = 1000, .handle = socket}).result);
        CHECK_EQUAL(NETWORK_BAD_REQUEST, ours.Receive(CLIENT, socket, 0).result);
        CHECK_EQUAL(NETWORK_BAD_REQUEST, ours.Send(CLIENT, socket, "x", no_family).result);
    }

    //  Both ways, with bytes at every stage, and more of them than one piece of state holds.

    TEST(NetworkServiceSwapTests, AConnectionGoesOnWithItsHandle)
    {
        constexpr size_t TOTAL = 200000;
        constexpr uint32_t SWAPS = 6;

        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        Host &peer = network->peer_;
        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());
        size_t sent = 0;
        size_t received = 0;
        size_t echoed = 0;
        size_t returned = 0;
        size_t wrong = 0;
        uint32_t swaps = 0;
        size_t most_pieces = 0;

        const auto byte_at = [](size_t position) { return static_cast<uint8_t>(position * 31 / 7); };

        const auto send = [&](Host &host, uint32_t client, uint64_t handle, size_t from, size_t most)
        {
            const size_t length = minstd::min<size_t>(9000, most - from);

            for (size_t i = 0; i < length; i++)
            {
                (*host.data_)[i] = byte_at(from + i);
            }

            return (length == 0) ? 0 : host.Ask(client, {.operation = NETWORK_SEND, .handle = handle}, length).size;
        };

        const auto receive = [&](Host &host, uint32_t client, uint64_t handle, size_t from)
        {
            const NetworkReply reply = host.Receive(client, handle, 2500);

            CHECK_TRUE((reply.result == NETWORK_SUCCESS) || (reply.result == NETWORK_WOULD_BLOCK));

            for (size_t i = 0; i < reply.length; i++)
            {
                wrong += ((*host.data_)[i] == byte_at(from + i)) ? 0 : 1;
            }

            return reply.length;
        };

        for (uint32_t round = 0; (returned < TOTAL) && (round < 10000); round++)
        {
            sent += send(ours, CLIENT, connection.ours_, sent, TOTAL);
            received += receive(peer, KERNEL, connection.peers_, received);
            echoed += send(peer, KERNEL, connection.peers_, echoed, received);
            returned += receive(ours, CLIENT, connection.ours_, returned);

            if ((round % 12) == 11)
            {
                if (swaps < SWAPS)
                {
                    ours.Swap();
                    swaps++;
                    most_pieces = minstd::max(most_pieces, kept_state.count_);
                }
            }

            network->Run(milliseconds(10));
        }

        CHECK_EQUAL(TOTAL, returned);
        CHECK_EQUAL(0U, wrong);
        CHECK_EQUAL(SWAPS, swaps);
        CHECK_TRUE(most_pieces > 1);

        CHECK_EQUAL(NETWORK_SUCCESS, peer.Ask(KERNEL, {.operation = NETWORK_SHUTDOWN, .handle = connection.peers_}).result);
        network->Run();
        CHECK_EQUAL(NETWORK_ENDED, ours.Receive(CLIENT, connection.ours_).result);
    }

    TEST(NetworkServiceSwapTests, AListenerGoesOnWithTheConnectionsItHolds)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        Host &peer = network->peer_;
        const NetworkAddress port = {.family = NETWORK_IPV4, .port = 80, .bytes = {}};
        const NetworkAddress our_port = {.family = NETWORK_IPV4, .port = 80, .bytes = {10, 0, 0, 1}};
        const uint64_t listener = ours.Ask(CLIENT, {.operation = NETWORK_LISTEN, .address = port}).handle;
        const uint64_t before = peer.Ask(KERNEL, {.operation = NETWORK_CONNECT, .address = our_port}).handle;

        network->Run();
        ours.Swap();

        const uint64_t after = peer.Ask(KERNEL, {.operation = NETWORK_CONNECT, .address = our_port}).handle;

        network->Run();
        CHECK_EQUAL(NETWORK_SUCCESS, peer.State(KERNEL, before));
        CHECK_EQUAL(NETWORK_SUCCESS, peer.State(KERNEL, after));

        for (const uint64_t caller : {before, after})
        {
            const NetworkReply accepted = ours.Ask(CLIENT, {.operation = NETWORK_ACCEPT, .handle = listener});

            CHECK_EQUAL(NETWORK_SUCCESS, accepted.result);
            CHECK_EQUAL(5U, peer.Send(KERNEL, caller, "hello").size);
            network->Run();
            CHECK_TRUE(ours.Text(ours.Receive(CLIENT, accepted.handle)) == "hello");
        }

        CHECK_EQUAL(NETWORK_WOULD_BLOCK, ours.Ask(CLIENT, {.operation = NETWORK_ACCEPT, .handle = listener}).result);
        CHECK_EQUAL(NETWORK_PORT_IN_USE, ours.Ask(CLIENT, {.operation = NETWORK_LISTEN, .address = port}).result);
    }

    //  The listener's port comes from the state, and the client's count from the sockets that came with it.

    TEST(NetworkServiceSwapTests, AListenersClientKeepsToItsPortsLimit)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        Host &peer = network->peer_;
        const NetworkAddress port = {.family = NETWORK_IPV4, .port = 80, .bytes = {}};
        const NetworkAddress our_port = {.family = NETWORK_IPV4, .port = 80, .bytes = {10, 0, 0, 1}};
        RecordBuilder record;

        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_NETWORK);
        record.Attribute(NETWORK_SCOPE_LISTEN_TCP, uint64_t{80});
        record.Attribute(NETWORK_SCOPE_CONNECTIONS, uint64_t{2});
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_NETWORK);
        record.Attribute(NETWORK_SCOPE_LISTEN_TCP, uint64_t{81});
        ours.grants_.Set(CLIENT, record.Entries());

        const uint64_t listener = ours.Ask(CLIENT, {.operation = NETWORK_LISTEN, .address = port}).handle;

        for (int i = 0; i < 3; i++)
        {
            CHECK_EQUAL(NETWORK_SUCCESS, peer.Ask(KERNEL, {.operation = NETWORK_CONNECT, .address = our_port}).result);
        }

        network->Run();
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(CLIENT, {.operation = NETWORK_ACCEPT, .handle = listener}).result);

        ours.Swap();
        network->Run();

        const NetworkReply second = ours.Ask(CLIENT, {.operation = NETWORK_ACCEPT, .handle = listener});

        CHECK_EQUAL(NETWORK_SUCCESS, second.result);
        CHECK_EQUAL(NETWORK_NO_ROOM, ours.Ask(CLIENT, {.operation = NETWORK_ACCEPT, .handle = listener}).result);

        CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(CLIENT, {.operation = NETWORK_CLOSE, .handle = second.handle}).result);
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(CLIENT, {.operation = NETWORK_ACCEPT, .handle = listener}).result);
    }

    TEST(NetworkServiceSwapTests, SocketsLookupsAndPingsStartAgain)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        Host &peer = network->peer_;
        const NetworkReply server = peer.Ask(KERNEL, {.operation = NETWORK_OPEN_UDP, .address = PEER_ADDRESS});
        const NetworkReply socket = ours.Ask(CLIENT, {.operation = NETWORK_OPEN_UDP});
        const NetworkReply done = ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = PEER_ADDRESS, .length = 56, .timeout_ms = 1000, .sequence = 1});

        network->Run();

        const NetworkReply waiting = ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = SILENT_ADDRESS, .length = 56, .timeout_ms = 1000, .sequence = 2});
        const NetworkReply lookup = ours.Ask(CLIENT, {.operation = NETWORK_LOOKUP, .name_length = 9, .name = "localhost"});

        ours.Swap();
        network->Run();

        CHECK_EQUAL(NETWORK_SUCCESS, ours.State(CLIENT, done.handle));
        CHECK_EQUAL(NETWORK_SUCCESS, ours.State(CLIENT, lookup.handle));
        CHECK_EQUAL(NETWORK_WOULD_BLOCK, ours.State(CLIENT, waiting.handle));
        CHECK_TRUE((ours.Told() & (1U << CLIENT)) != 0);

        CHECK_EQUAL(8U, ours.Send(CLIENT, socket.handle, "datagram", PEER_ADDRESS).size);
        network->Run();
        CHECK_EQUAL(socket.address.port, peer.Receive(KERNEL, server.handle).address.port);

        network->Run(milliseconds(4000));
        CHECK_EQUAL(NETWORK_TIMED_OUT, ours.State(CLIENT, waiting.handle));
    }

    TEST(NetworkServiceSwapTests, WhatCannotBeOpenedAgainIsClosed)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const NetworkReply ping = ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = PEER_ADDRESS, .length = 56, .timeout_ms = 1000, .sequence = 1});

        CHECK_EQUAL(NETWORK_SUCCESS, ours.Configure(KERNEL, {.family = NETWORK_IPV4, .mode = NETWORK_OFF}).result);
        ours.Swap();

        CHECK_EQUAL(NETWORK_CLOSED, ours.State(CLIENT, ping.handle));
        CHECK_EQUAL(sizeof(NetworkEvent), ours.Ask(CLIENT, {.operation = NETWORK_EVENTS}).length);
        CHECK_EQUAL(ping.handle, ours.ReportAt<NetworkEvent>().handle);
        ours.Swap();
        CHECK_EQUAL(NETWORK_CLOSED, ours.State(CLIENT, ping.handle));
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Close(CLIENT, ping.handle));
        CHECK_EQUAL(NETWORK_BAD_HANDLE, ours.State(CLIENT, ping.handle));
    }

    TEST(NetworkServiceSwapTests, EveryClientIsToldToLookAgain)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        Host &peer = network->peer_;
        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());

        (void)ours.Told();
        (void)ours.Ask(CLIENT, {.operation = NETWORK_EVENTS});

        for (const bool told_before : {false, true})
        {
            CHECK_EQUAL(5U, peer.Send(KERNEL, connection.peers_, "hello").size);
            network->Run(milliseconds(500));        //  the peer waits for the last ACK before it sends again
            CHECK_TRUE(!told_before || ((ours.Told() & (1U << CLIENT)) != 0));
            ours.Swap();
            CHECK_TRUE((ours.Told() & (1U << CLIENT)) != 0);
            CHECK_TRUE((ours.Told() & (1U << CLIENT)) == 0);
            CHECK_EQUAL(sizeof(NetworkEvent), ours.Ask(CLIENT, {.operation = NETWORK_EVENTS}).length);
            CHECK_EQUAL(connection.ours_, ours.ReportAt<NetworkEvent>().handle);
            CHECK_TRUE((ours.ReportAt<NetworkEvent>().events & NETWORK_READABLE) != 0);
            CHECK_TRUE(ours.Text(ours.Receive(CLIENT, connection.ours_)) == "hello");
        }
    }

    TEST(NetworkServiceSwapTests, TheConfigurationItWasToldAlreadyChangesNothingOnce)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());

        const auto address_state = [&ours]()
        {
            CHECK_EQUAL(sizeof(NetworkInterface), ours.Ask(CLIENT, {.operation = NETWORK_INTERFACE, .interface = 1}).length);

            return ours.ReportAt<NetworkInterface>().ipv4.state;
        };

        ours.Swap();
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_ADDRESS_IN_USE), address_state());
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Configure(KERNEL, Network::Static(OUR_ADDRESS)).result);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_ADDRESS_IN_USE), address_state());
        CHECK_EQUAL(NETWORK_SUCCESS, ours.State(CLIENT, connection.ours_));

        CHECK_EQUAL(NETWORK_SUCCESS, ours.Configure(KERNEL, Network::Static(OUR_ADDRESS)).result);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_ADDRESS_CHECKING), address_state());

        network->Run(milliseconds(10000));
        ours.Swap();
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Configure(KERNEL, Network::Static(SILENT_ADDRESS)).result);
        CHECK_EQUAL(static_cast<uint32_t>(NETWORK_ADDRESS_CHECKING), address_state());
    }

    TEST(NetworkServiceSwapTests, StateThatMakesNoSenseLeavesTheServiceAsNew)
    {
        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());

        ours.PassOn();
        kept_state.lengths_[kept_state.count_ - 1]--;
        CHECK_FALSE(ours.Replace());
        CHECK_EQUAL(NETWORK_STALE_HANDLE, ours.State(CLIENT, connection.ours_));
        CHECK_EQUAL(0U, ours.Told());
        CHECK_EQUAL(NETWORK_SUCCESS, ours.Configure(KERNEL, Network::Static(OUR_ADDRESS)).result);
        network->Run(milliseconds(10000));

        const NetworkReply opened = ours.Ask(CLIENT, {.operation = NETWORK_CONNECT, .address = PEER_ADDRESS});

        network->Run();
        CHECK_EQUAL(NETWORK_SUCCESS, ours.State(CLIENT, opened.handle));

        CHECK_FALSE(StateTaker().HasMore());
    }

    //  A damaged state is refused, or gives a service that still answers.

    TEST(NetworkServiceSwapTests, AnyDamagedStateIsSurvived)
    {
        constexpr uint32_t DAMAGED = 400;

        auto network = dynamic_new<Network>();
        Host &ours = network->ours_;
        const Network::Connection connection = network->Connect(CLIENT, network->PeerListens());

        (void)ours.Ask(CLIENT, {.operation = NETWORK_OPEN_UDP});
        (void)ours.Ask(CLIENT, {.operation = NETWORK_LOOKUP, .name_length = 9, .name = "localhost"});
        (void)ours.Ask(CLIENT, {.operation = NETWORK_PING, .address = PEER_ADDRESS, .length = 56, .timeout_ms = 1000, .sequence = 1});
        ours.PassOn();

        const uint64_t length = kept_state.Length();
        uint32_t refused = 0;

        CHECK_EQUAL(1U, kept_state.count_);

        for (uint32_t i = 0; i < DAMAGED; i++)
        {
            uint8_t &byte = kept_state.pieces_[0][(i * 7919U) % length];
            const uint8_t was = byte;

            byte = static_cast<uint8_t>(was ^ (1U << (i % 8)));
            kept_state.next_ = 0;
            refused += ours.Replace() ? 0 : 1;
            byte = was;

            ours.service_->TakeEvents([](uint32_t) {});
            (void)ours.State(CLIENT, connection.ours_);
            CHECK_EQUAL(NETWORK_SUCCESS, ours.Ask(CLIENT, {.operation = NETWORK_INTERFACE, .interface = 1}).result);
            ours.device_.Unplug();
            ours.ForgetOldOnes();
        }

        CHECK_TRUE((refused > 0) && (refused < DAMAGED));
    }

    TEST(NetworkServiceSwapTests, SaysWhenTheKernelDidNotTakeAllOfTheState)
    {
        const minstd::array<uint8_t, 1000> bytes = {};

        for (const size_t most : {size_t{0}, size_t{1}, size_t{2}})
        {
            StatePasser passer;

            kept_state.most_ = most;

            for (size_t written = 0; written < PROGRAM_STATE_MAX + 1; written += bytes.size())
            {
                passer.write(byte_view(bytes));
            }

            CHECK_EQUAL(most == 2, passer.Finish());
        }

        CHECK_EQUAL(66000U, kept_state.Length());
    }
} // namespace
