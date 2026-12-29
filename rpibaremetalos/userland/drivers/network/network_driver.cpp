// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The network service: serves the network channel (network.h) with a TCP/IP stack on the packet rings of the NICs' drivers.

#include <string.h>

#include <algorithm>
#include <utility>

#include <minimaltcpip.h>
#include <sha2.h>

#include "heaps.h"
#include "ring_interface.h"
#include "socket_service.h"
#include "start_information.h"
#include "system_calls.h"
#include "wifi.h"

namespace
{
    using minimaltcpip::milliseconds;
    using minimaltcpip::network_stack;
    using minimaltcpip::stack_key;
    using minimaltcpip::stack_time;
    using minstd::byte_view;

    //  Not 0, which waits forever.

    constexpr uint64_t POLL_US = 1;

    constexpr uint32_t PI_3 = 3;

    [[noreturn]] void Fail(const char *what)
    {
        sc_Write("network service: ");
        sc_Write(what);
        sc_Write("\n");
        sc_Exit();

        for (;;)
        {
        }
    }

    stack_time Now()
    {
        uint64_t ticks;
        uint64_t ticks_per_second;

        __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(ticks_per_second));

        return stack_time(milliseconds((ticks * 1000) / ticks_per_second));
    }

    struct NicDefinition
    {
        uint64_t argument_;
        minstd::string_view name_;
        minstd::string_view channel_;
    };

    constexpr NicDefinition NICS[] = {
        {.argument_ = NETWORK_ARGUMENT_TEST_NIC, .name_ = "tnic0", .channel_ = CHANNEL_NAME_TEST_NIC},
        {.argument_ = NETWORK_ARGUMENT_WIFI, .name_ = "wlan0", .channel_ = CHANNEL_NAME_WIFI},
    };

    constexpr size_t MAX_NICS = sizeof(NICS) / sizeof(NICS[0]);

    //  What must be hard to guess, each part telling nothing of the others.

    struct Secrets
    {
        explicit Secrets(const StartInformation &start)
        {
            const minimalcrypto::sha512::digest_type digest = minimalcrypto::sha512().update(byte_view(start.random_)).finish();

            static_assert(stack_key::LENGTH + sizeof(instance_) + sizeof(tokens_) <= minimalcrypto::sha512::DIGEST_SIZE);

            key_.append(digest.view().first(stack_key::LENGTH));
            instance_ = digest.view().be32(stack_key::LENGTH);

            for (size_t i = 0; i < MAX_NICS; i++)
            {
                tokens_[i] = digest.view().be32(stack_key::LENGTH + sizeof(instance_) + (i * sizeof(uint32_t)));
            }
        }

        minstd::byte_buffer<stack_key::LENGTH> key_;
        uint32_t instance_;             //  of the handles
        uint32_t tokens_[MAX_NICS];     //  each NIC's driver sees its own
    };

    //  The stack's run_once() ends in sleep(), so that is where this waits, for whatever comes first: a request, an event or
    //      a timer of the stack's.  One thread runs it all, so nothing needs a lock, and nothing may wait for the network.

    class EventLoop final : public minimaltcpip::stack_platform
    {
    public:
        void Open()
        {
            uint64_t page = 0;
            uint64_t data_size = 0;

            if ((sc_ChannelOpen(CHANNEL_NAME_NETWORK, &channel_, &page, &data_size) != CHANNEL_SUCCESS) || (data_size < NETWORK_DATA_SIZE))
            {
                Fail("the network channel did not open");
            }

            page_ = reinterpret_cast<uint8_t *>(page);
        }

        void Add(RingInterface &nic)
        {
            nics_[nic_count_++] = minstd::reference_wrapper<RingInterface>(nic);
        }

        minstd::byte_region Data() const
        {
            return minstd::byte_region(page_ + CHANNEL_DATA_OFFSET, NETWORK_DATA_SIZE);
        }

        [[noreturn]] void Run(network_stack &stack, SocketService &service)
        {
            service_ = minstd::reference_wrapper<SocketService>(service);

            for (;;)
            {
                rung_ = false;
                received_ = false;

                stack.run_once();

                if (!received_)
                {
                    Receive(POLL_US);       //  more frames wait, but so may clients
                }

                Handle(service);
            }
        }

        void lock() override {}
        void unlock() override {}
        void wake_all(uint32_t) override {}

        void wait(uint32_t, const minimaltcpip::wait_condition &, milliseconds) override
        {
            Fail("the stack waited");
        }

        void ring() override
        {
            rung_ = true;
        }

        void sleep(milliseconds timeout) override
        {
            const stack_time time = now();
            milliseconds limit = timeout;

            for (uint32_t i = 0; i < nic_count_; i++)
            {
                limit = minstd::min(limit, minstd::max(nics_[i]->get().LookAt() - time, milliseconds(0)));
            }

            const uint64_t limit_ms = static_cast<uint64_t>(limit.count());

            Receive((rung_ || (limit_ms == 0)) ? POLL_US : limit_ms * 1000);
        }

        stack_time now() const override
        {
            return Now();
        }

    private:
        uint32_t channel_ = 0;
        uint8_t *page_ = nullptr;
        minstd::optional<minstd::reference_wrapper<SocketService>> service_;
        minstd::array<minstd::optional<minstd::reference_wrapper<RingInterface>>, MAX_NICS> nics_;
        uint32_t nic_count_ = 0;

        bool rung_ = false;
        bool received_ = false;
        int length_ = CHANNEL_TIMED_OUT;
        ChannelRequest from_ = {};

        void Receive(uint64_t timeout_us)
        {
            for (uint32_t i = 0; i < nic_count_; i++)
            {
                nics_[i]->get().Flush();
            }

            service_->get().TakeEvents([this](uint32_t client) { Tell(client); });

            length_ = sc_ChannelReceiveFrom(channel_, timeout_us, &from_);
            received_ = true;
        }

        void Tell(uint32_t client)
        {
            if (client != CHANNEL_KERNEL_CLIENT)
            {
                sc_ChannelNotify(channel_, client);
                return;
            }

            const NetworkPost post = {.kind = NETWORK_POST_CHANGED};

            sc_ChannelPost(channel_, &post, sizeof(post));
        }

        void Handle(SocketService &service)
        {
            uint64_t events = 0;

            if (length_ >= 0)
            {
                Reply(service);
            }
            else if (length_ == CHANNEL_EVENT)
            {
                if (sc_EventWait(EVENT_NO_WAIT, &events) != CHANNEL_SUCCESS)
                {
                    events = 0;
                }
            }
            else if (length_ == CHANNEL_CLIENT_EXITED)
            {
                service.ClientExited(from_.client);
            }
            else if (length_ == CHANNEL_QUIESCE)
            {
                sc_DriverHandOver();
            }
            else if (length_ != CHANNEL_TIMED_OUT)
            {
                Fail("a receive failed");
            }

            for (uint32_t i = 0; i < nic_count_; i++)
            {
                RingInterface &nic = nics_[i]->get();

                if (nic.LookDue(events) && nic.Look())
                {
                    service.InterfaceChanged();
                }
            }
        }

        void Reply(SocketService &service)
        {
            NetworkReply reply = {.result = NETWORK_BAD_REQUEST, .length = 0, .handle = 0, .size = 0, .address = {}};

            if (length_ == sizeof(NetworkRequest))
            {
                NetworkRequest request;

                memcpy(&request, page_ + CHANNEL_REQUEST_OFFSET, sizeof(request));
                reply = service.Serve(from_.client, request, from_.data_length);
            }

            memcpy(page_ + CHANNEL_REPLY_OFFSET, &reply, sizeof(reply));
            sc_ChannelReply(channel_, sizeof(reply), reply.length);
        }
    };

    minimaltcpip::tcp_buffer_sizes TcpBufferSizes(uint32_t board_type)
    {
        const uint32_t size = (board_type == PI_3) ? 64 * 1024 : 256 * 1024;

        return {.send_ = size, .receive_ = size};
    }
} // namespace

extern "C" int main(const StartInformation *start)
{
    if (sc_DriverTakeOver() != DRIVER_SUCCESS)
    {
        Fail("it could not take over");
    }

    const Secrets secrets(*start);
    const stack_key::parse_result key = stack_key::from_bytes(secrets.key_.view());

    static EventLoop loop;

    loop.Open();

    if (!key)
    {
        Fail("it was given no random numbers");
    }

    network_stack::create_result stack = network_stack::create(__os_dynamic_heap_resource, *key, loop, TcpBufferSizes(start->board_type_));

    if (!stack)
    {
        Fail(network_stack::to_string(stack.result_code()).data());
    }

    static SocketService service(**stack, secrets.instance_, loop.Data());

    static minstd::array<minstd::optional<RingInterface>, MAX_NICS> nics;

    for (size_t i = 0; i < MAX_NICS; i++)
    {
        if ((start->argument_ & NICS[i].argument_) == 0)
        {
            continue;
        }

        RingInterface &nic = nics[i].emplace(NICS[i].name_, loop, secrets.tokens_[i], __os_dynamic_heap_resource);

        if (!nic.Connect(NICS[i].channel_))
        {
            Fail("a NIC's channel refused it");
        }

        if (!service.AddInterface(nic))
        {
            Fail("the stack took no interface");
        }

        loop.Add(nic);
    }

    loop.Run(**stack, service);
}
