// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The network service's interface to a NIC's driver, on the system calls below, which stand in for both.

#include "../../userland/services/network/ring_interface.cpp"

#include "heaps.h"

namespace
{
    using minimaltcpip::network_interface;

    using TransmitCode = network_interface::transmit_result_code;
    using ReceiveCode = network_interface::receive_result_code;

    constexpr uint32_t NIC_CHANNEL = 4;
    constexpr uint32_t MTU = 1500;

    //  A NIC driver, and the kernel between it and its client.

    struct FakeNic
    {
        alignas(8) uint8_t memory_[PACKET_RING_DATA_SIZE];
        bool served_;
        bool rings_free_;
        bool accepts_;
        uint32_t attaches_;
        uint32_t signals_;
        uint32_t restarts_;
        PacketRingStatus status_;

        void Start()
        {
            memset(memory_, 0, sizeof(memory_));
            served_ = true;
            rings_free_ = true;
            accepts_ = true;
            attaches_ = 0;
            signals_ = 0;
            restarts_ = 0;
            status_ = {.sequence = 0, .token = 0, .link_up = 1, .mtu = MTU, .mac = {2, 0, 0, 0, 0, 1}, .reserved = {}, .link_ups = 1};
            Show();
        }

        void Show()
        {
            memcpy(memory_ + PACKET_RING_STATUS_OFFSET, &status_, sizeof(status_));
        }

        void SetLink(bool up)
        {
            status_.link_ups += (up && (status_.link_up == 0)) ? 1 : 0;
            status_.link_up = up ? 1 : 0;
            Show();
        }

        //  A new one, which leaves the rings alone until a client attaches.

        void Replace()
        {
            status_.token = 0;
            status_.link_up = 1;
            status_.link_ups = 1;
            Show();
        }

        uint32_t &Index(uint32_t offset)
        {
            return *reinterpret_cast<uint32_t *>(memory_ + offset);
        }

        void Deliver(size_t length)
        {
            uint8_t *slot = memory_ + PACKET_RING_RX_OFFSET + ((Index(PACKET_RING_RX_HEAD_OFFSET) % PACKET_RING_SLOTS) * PACKET_RING_SLOT_SIZE);
            const uint16_t slot_length = static_cast<uint16_t>(length);

            memcpy(slot, &slot_length, sizeof(slot_length));
            Index(PACKET_RING_RX_HEAD_OFFSET)++;
        }

        int32_t Attach(uint32_t token)
        {
            attaches_++;

            if (!accepts_ || (token == 0))
            {
                return -1;
            }

            Index(PACKET_RING_TX_HEAD_OFFSET) = 0;
            Index(PACKET_RING_TX_TAIL_OFFSET) = 0;
            Index(PACKET_RING_RX_HEAD_OFFSET) = 0;
            Index(PACKET_RING_RX_TAIL_OFFSET) = 0;
            status_.token = token;
            Show();

            return 0;
        }
    };

    FakeNic nic;

    class TestClock final : public minimaltcpip::stack_platform
    {
    public:
        void lock() override {}
        void unlock() override {}
        void wait(uint32_t, const minimaltcpip::wait_condition &, milliseconds) override {}
        void wake_all(uint32_t) override {}
        void ring() override {}
        void sleep(milliseconds) override {}

        stack_time now() const override
        {
            return now_;
        }

        stack_time now_{milliseconds(1000)};
    };

    ethernet_frame Frame(size_t length)
    {
        static const uint8_t zeros[ethernet_frame::CAPACITY] = {};

        return ethernet_frame(minstd::byte_view(zeros).first(length));
    }
} // namespace

extern "C"
{
    void sc_Write(const char *) {}

    int sc_ChannelConnect(const char *, uint32_t *handle, uint64_t *data_size)
    {
        *handle = NIC_CHANNEL;
        *data_size = PACKET_RING_DATA_SIZE;
        return CHANNEL_SUCCESS;
    }

    int sc_ChannelMapRings(uint32_t, uint64_t *data)
    {
        *data = reinterpret_cast<uint64_t>(nic.memory_);
        return nic.rings_free_ ? CHANNEL_SUCCESS : CHANNEL_BUSY;
    }

    int sc_ChannelNotify(uint32_t, uint32_t)
    {
        nic.signals_++;
        return nic.served_ ? CHANNEL_SUCCESS : CHANNEL_NO_SERVER;
    }

    int sc_ServerRestart(uint32_t)
    {
        nic.restarts_++;
        return CHANNEL_SUCCESS;
    }

    int sc_ChannelCall(uint32_t, ChannelClientCall *call)
    {
        const PacketRingAttachRequest &request = *static_cast<const PacketRingAttachRequest *>(call->request);
        const PacketRingAttachReply reply = {.result = nic.Attach(request.token)};

        memcpy(call->reply, &reply, sizeof(reply));
        call->reply_length = sizeof(reply);

        return CHANNEL_SUCCESS;
    }
}

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(NetworkRingInterfaceTests)
    {
        TestClock clock;
        RingInterface interface{"test-nic", clock, UINT32_MAX - 1, __os_dynamic_heap_resource};

        void setup() override
        {
            nic.Start();
            CHECK_EQUAL(CHANNEL_SUCCESS, interface.Connect("test-nic"));
        }
    };
#pragma GCC diagnostic pop

    TEST(NetworkRingInterfaceTests, AttachesAndTakesTheDriversLink)
    {
        CHECK_FALSE(interface.link_up());
        CHECK_TRUE(interface.LookDue(0));
        CHECK_TRUE(interface.Look());
        CHECK_TRUE(interface.link_up());
        CHECK_EQUAL(1U, interface.link_ups());
        CHECK_EQUAL(MTU, *interface.mtu());
        CHECK_TRUE(interface.address() == mac_address(2, 0, 0, 0, 0, 1));
        CHECK_FALSE(interface.LookDue(0));
        CHECK_FALSE(interface.Look());
        CHECK_EQUAL(1U, nic.attaches_);
    }

    TEST(NetworkRingInterfaceTests, IsDueForItsOwnDriversEventsOnly)
    {
        (void)interface.Look();

        CHECK_TRUE(interface.LookDue(CHANNEL_EVENT_BIT(NIC_CHANNEL)));
        CHECK_FALSE(interface.LookDue(~CHANNEL_EVENT_BIT(NIC_CHANNEL)));
    }

    TEST(NetworkRingInterfaceTests, TriesAgainUntilTheDriverTakesIt)
    {
        bool *const obstacles[] = {&nic.rings_free_, &nic.accepts_};

        for (bool *obstacle : obstacles)
        {
            *obstacle = false;
        }

        for (bool *obstacle : obstacles)
        {
            CHECK_FALSE(interface.Look());
            CHECK_FALSE(interface.LookDue(0));
            CHECK_TRUE(interface.transmit(Frame(60)).result_code() == TransmitCode::LINK_DOWN);
            CHECK_TRUE(interface.receive().result_code() == ReceiveCode::EMPTY);
            clock.now_ += RETRY;
            CHECK_TRUE(interface.LookDue(0));
            *obstacle = true;
        }

        CHECK_TRUE(interface.Look());
        CHECK_TRUE(interface.link_up());
    }

    TEST(NetworkRingInterfaceTests, WaitsForTheEventOfADriversFirstReceive)
    {
        nic.served_ = false;
        CHECK_FALSE(interface.Look());
        clock.now_ += RETRY;
        CHECK_FALSE(interface.LookDue(0));
        CHECK_EQUAL(0U, nic.attaches_);

        nic.served_ = true;
        CHECK_TRUE(interface.LookDue(CHANNEL_EVENT_BIT(NIC_CHANNEL)));
        CHECK_TRUE(interface.Look());
        CHECK_TRUE(interface.link_up());
    }

    TEST(NetworkRingInterfaceTests, SignalsTheDriverInBatches)
    {
        (void)interface.Look();
        nic.signals_ = 0;

        for (uint32_t i = 0; i < FRAMES_PER_SIGNAL + 1; i++)
        {
            CHECK_TRUE(interface.transmit(Frame(60)).has_value());
        }

        CHECK_EQUAL(1U, nic.signals_);
        interface.Flush();
        interface.Flush();
        CHECK_EQUAL(2U, nic.signals_);
        CHECK_EQUAL(FRAMES_PER_SIGNAL + 1, nic.Index(PACKET_RING_TX_HEAD_OFFSET));

        while (interface.transmit(Frame(60)))
        {
        }

        CHECK_EQUAL(PACKET_RING_SLOTS, nic.Index(PACKET_RING_TX_HEAD_OFFSET));
        CHECK_TRUE(interface.transmit(Frame(60)).result_code() == TransmitCode::FULL);
        CHECK_EQUAL(PACKET_RING_SLOTS, interface.counters().frames_sent_);
    }

    TEST(NetworkRingInterfaceTests, GivesTheFramesTheDriverDelivered)
    {
        (void)interface.Look();
        nic.Deliver(60);
        nic.Deliver(1514);

        CHECK_EQUAL(60U, (*interface.receive())->length());
        CHECK_EQUAL(1514U, (*interface.receive())->length());
        CHECK_TRUE(interface.receive().result_code() == ReceiveCode::EMPTY);
        CHECK_EQUAL(2U, nic.Index(PACKET_RING_RX_TAIL_OFFSET));
        CHECK_EQUAL(1574U, interface.counters().bytes_received_);
    }

    TEST(NetworkRingInterfaceTests, TracesWhatTheStackWouldTake)
    {
        const auto frame = [](uint8_t first, uint16_t ethertype)
        {
            minstd::byte_buffer<200> bytes(minstd::byte_view(minstd::array<uint8_t, 12>{first, 0, 0, 0, 0, 9, 2, 0, 0, 0, 0, 1}.data(), 12));

            bytes.append_be16(ethertype);
            bytes.append_zeros(186);

            return ethernet_frame(bytes.view());
        };

        (void)interface.Look();
        CHECK_FALSE(interface.traced_frame(0).has_value());
        (void)interface.transmit(frame(2, 0x0800));
        CHECK_FALSE(interface.traced_frame(0).has_value());

        CHECK_TRUE(interface.start_trace());

        for (const auto &each : {frame(2, 0x0800), frame(0xFF, 0x0800), frame(0xFF, 0x0806), frame(0x33, 0x86DD), frame(2, 0x1234)})
        {
            (void)interface.transmit(each);
        }

        CHECK_FALSE(interface.traced_frame(3).has_value());

        for (uint32_t i = 0; i < 3; i++)
        {
            const auto traced = interface.traced_frame(i);

            CHECK_TRUE(traced->outbound_);
            CHECK_EQUAL(200U, traced->length_);
            CHECK_EQUAL(minimaltcpip::frame_trace::BYTES, traced->bytes_.length());
        }

        for (uint32_t i = 0; i < 40; i++)
        {
            CHECK_TRUE(interface.transmit(frame(2, 0x0800)).has_value());
            nic.Index(PACKET_RING_TX_TAIL_OFFSET) = nic.Index(PACKET_RING_TX_HEAD_OFFSET);
        }

        CHECK_TRUE(interface.traced_frame(31).has_value());
        CHECK_FALSE(interface.traced_frame(32).has_value());

        CHECK_TRUE(interface.start_trace());
        CHECK_FALSE(interface.traced_frame(0).has_value());
    }

    TEST(NetworkRingInterfaceTests, CountsALinkThatWasDownBetweenTwoLooks)
    {
        (void)interface.Look();
        nic.SetLink(false);
        nic.SetLink(true);
        CHECK_TRUE(interface.Look());
        CHECK_TRUE(interface.link_up());
        CHECK_EQUAL(2U, interface.link_ups());

        nic.SetLink(false);
        CHECK_TRUE(interface.Look());
        CHECK_FALSE(interface.link_up());
        CHECK_EQUAL(2U, interface.link_ups());
    }

    TEST(NetworkRingInterfaceTests, AttachesToEachNewDriver)
    {
        (void)interface.Look();
        CHECK_TRUE(interface.transmit(Frame(60)).has_value());

        for (uint32_t i = 2; i < 5; i++)
        {
            const uint32_t token = nic.status_.token;

            nic.Replace();
            CHECK_TRUE(interface.Look());
            CHECK_TRUE(interface.link_up());
            CHECK_EQUAL(i, interface.link_ups());
            CHECK_EQUAL(i, nic.attaches_);
            CHECK_TRUE((nic.status_.token != 0) && (nic.status_.token != token));
            CHECK_TRUE(interface.transmit(Frame(60)).has_value());
            CHECK_EQUAL(1U, nic.Index(PACKET_RING_TX_HEAD_OFFSET));
        }
    }

    TEST(NetworkRingInterfaceTests, HasADriverThatBreaksTheProtocolRestarted)
    {
        (void)interface.Look();
        nic.Index(PACKET_RING_RX_HEAD_OFFSET) = PACKET_RING_SLOTS + 1;
        CHECK_TRUE(interface.receive().result_code() == ReceiveCode::DRIVER_FAILED);
        CHECK_EQUAL(1U, nic.restarts_);
        CHECK_FALSE(interface.link_up());

        //  It is still there until the kernel has killed it.

        CHECK_FALSE(interface.Look());
        CHECK_EQUAL(1U, nic.attaches_);

        nic.Replace();
        CHECK_TRUE(interface.Look());

        nic.Deliver(PACKET_RING_MAX_FRAME + 1);
        CHECK_TRUE(interface.receive().result_code() == ReceiveCode::DRIVER_FAILED);
        CHECK_EQUAL(2U, nic.restarts_);

        nic.Replace();
        CHECK_TRUE(interface.Look());
        nic.status_.mtu = PACKET_RING_MAX_FRAME;
        nic.Show();
        CHECK_TRUE(interface.Look());
        CHECK_FALSE(interface.link_up());
        CHECK_EQUAL(3U, nic.restarts_);
    }

    TEST(NetworkRingInterfaceTests, AttachesAgainIfABrokenDriverIsNotReplaced)
    {
        (void)interface.Look();
        nic.Index(PACKET_RING_TX_TAIL_OFFSET) = 1;
        CHECK_TRUE(interface.transmit(Frame(60)).result_code() == TransmitCode::DRIVER_FAILED);

        clock.now_ += RESTART_TIME;
        CHECK_TRUE(interface.LookDue(0));
        CHECK_TRUE(interface.Look());
        CHECK_TRUE(interface.link_up());
        CHECK_TRUE(interface.transmit(Frame(60)).has_value());
    }

    TEST(NetworkRingInterfaceTests, DoesNotBlameANewDriverForTheOldPositions)
    {
        (void)interface.Look();
        nic.Replace();
        nic.Index(PACKET_RING_RX_HEAD_OFFSET) = 1000;
        CHECK_TRUE(interface.receive().result_code() == ReceiveCode::DRIVER_FAILED);
        CHECK_EQUAL(0U, nic.restarts_);
        CHECK_TRUE(interface.LookDue(0));
        CHECK_TRUE(interface.Look());
        CHECK_TRUE(interface.link_up());
    }

    TEST(NetworkRingInterfaceTests, WaitsForAStatusBeingWritten)
    {
        (void)interface.Look();
        nic.status_.sequence = 1;
        nic.SetLink(false);
        CHECK_FALSE(interface.Look());
        CHECK_TRUE(interface.link_up());
        clock.now_ += RETRY;
        CHECK_TRUE(interface.LookDue(0));

        nic.status_.sequence = 2;
        nic.Show();
        CHECK_TRUE(interface.Look());
        CHECK_FALSE(interface.link_up());
    }

    //  The interface of the service that replaces another's in a swap.

    TEST(NetworkRingInterfaceTests, ALinkThatStaysUpIsNoNewLink)
    {
        RingInterface successor("test-nic", clock, 100, __os_dynamic_heap_resource);

        (void)interface.Look();
        CHECK_EQUAL(CHANNEL_SUCCESS, successor.Connect("test-nic"));
        successor.Resume(interface.Link());
        CHECK_TRUE(successor.link_up());
        CHECK_TRUE(successor.address() == interface.address());
        CHECK_EQUAL(MTU, *successor.mtu());

        //  The driver hasn't heard yet that the other has gone.

        nic.accepts_ = false;
        CHECK_FALSE(successor.Look());
        CHECK_TRUE(successor.link_up());
        CHECK_TRUE(successor.transmit(Frame(60)).result_code() == TransmitCode::LINK_DOWN);

        nic.accepts_ = true;
        clock.now_ += RETRY;
        CHECK_FALSE(successor.Look());
        CHECK_EQUAL(1U, successor.link_ups());
        CHECK_TRUE(successor.transmit(Frame(60)).has_value());
    }

    TEST(NetworkRingInterfaceTests, AResumedLinkFollowsTheDriver)
    {
        const struct
        {
            bool link_up_;
            uint32_t link_ups_;
            bool changed_;
            uint32_t expected_link_ups_;
        } cases[] = {
            {true, 1, false, 1},
            {true, 2, true, 2},
            {false, 1, true, 1},
        };

        (void)interface.Look();

        for (const auto &each : cases)
        {
            RingInterface successor("test-nic", clock, 100, __os_dynamic_heap_resource);

            CHECK_EQUAL(CHANNEL_SUCCESS, successor.Connect("test-nic"));
            successor.Resume(interface.Link());
            nic.status_.link_up = each.link_up_ ? 1 : 0;
            nic.status_.link_ups = each.link_ups_;
            nic.Show();
            CHECK_EQUAL(each.changed_, successor.Look());
            CHECK_EQUAL(each.link_up_, successor.link_up());
            CHECK_EQUAL(each.expected_link_ups_, successor.link_ups());
        }
    }

    TEST(NetworkRingInterfaceTests, AResumedLinkGoesDownWithoutADriver)
    {
        for (const bool served : {true, false})
        {
            RingInterface successor("test-nic", clock, 100, __os_dynamic_heap_resource);

            nic.Start();
            (void)interface.Look();
            CHECK_EQUAL(CHANNEL_SUCCESS, successor.Connect("test-nic"));
            successor.Resume({.link_up_ = true, .link_ups_ = 1, .drivers_link_ups_ = 1, .address_ = interface.address(), .mtu_ = MTU});
            nic.accepts_ = false;
            nic.served_ = served;
            CHECK_EQUAL(!served, successor.Look());
            CHECK_EQUAL(served, successor.link_up());

            clock.now_ += RESUME_TIME;
            CHECK_EQUAL(served, successor.LookDue(0));
            CHECK_EQUAL(served, successor.Look());
            CHECK_FALSE(successor.link_up());
        }
    }
} // namespace
