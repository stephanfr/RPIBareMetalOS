// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The network service: serves the network channel (network.h) with a TCP/IP stack on the packet rings of a NIC's driver.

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

    //  What must be hard to guess, each part telling nothing of the others.

    struct Secrets
    {
        explicit Secrets(const StartInformation &start)
        {
            const minimalcrypto::sha512::digest_type digest = minimalcrypto::sha512().update(byte_view(start.random_)).finish();

            static_assert(stack_key::LENGTH + sizeof(instance_) + sizeof(token_) <= minimalcrypto::sha512::DIGEST_SIZE);

            key_.append(digest.view().first(stack_key::LENGTH));
            instance_ = digest.view().be32(stack_key::LENGTH);
            token_ = digest.view().be32(stack_key::LENGTH + sizeof(instance_));
        }

        minstd::byte_buffer<stack_key::LENGTH> key_;
        uint32_t instance_;     //  of the handles
        uint32_t token_;        //  the NIC's driver sees it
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

        minstd::byte_region Data() const
        {
            return minstd::byte_region(page_ + CHANNEL_DATA_OFFSET, NETWORK_DATA_SIZE);
        }

        [[noreturn]] void Run(network_stack &stack, SocketService &service, RingInterface &nic)
        {
            service_ = minstd::reference_wrapper<SocketService>(service);
            nic_ = minstd::reference_wrapper<RingInterface>(nic);

            for (;;)
            {
                rung_ = false;
                received_ = false;

                stack.run_once();

                if (!received_)
                {
                    Receive(POLL_US);       //  more frames wait, but so may clients
                }

                Handle(service, nic);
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
            const milliseconds until_look = minstd::max(nic_->get().LookAt() - now(), milliseconds(0));
            const uint64_t limit_ms = static_cast<uint64_t>(minstd::min(timeout, until_look).count());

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
        minstd::optional<minstd::reference_wrapper<RingInterface>> nic_;

        bool rung_ = false;
        bool received_ = false;
        int length_ = CHANNEL_TIMED_OUT;
        ChannelRequest from_ = {};

        void Receive(uint64_t timeout_us)
        {
            nic_->get().Flush();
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

        void Handle(SocketService &service, RingInterface &nic)
        {
            bool look = nic.LookDue();

            if (length_ >= 0)
            {
                Reply(service);
            }
            else if (length_ == CHANNEL_EVENT)
            {
                uint64_t events;

                look = (sc_EventWait(EVENT_NO_WAIT, &events) == CHANNEL_SUCCESS) || look;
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

            if (look && nic.Look())
            {
                service.InterfaceChanged();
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

    static RingInterface nic(CHANNEL_NAME_TEST_NIC, loop, secrets.token_, __os_dynamic_heap_resource);

    if (!key || !nic.Connect(CHANNEL_NAME_TEST_NIC))
    {
        Fail(key ? "the NIC's channel refused it" : "it was given no random numbers");
    }

    network_stack::create_result stack = network_stack::create(__os_dynamic_heap_resource, *key, loop, TcpBufferSizes(start->board_type_));

    if (!stack)
    {
        Fail(network_stack::to_string(stack.result_code()).data());
    }

    static SocketService service(**stack, secrets.instance_, loop.Data());

    if (!service.AddInterface(nic))
    {
        Fail("the stack took no interface");
    }

    loop.Run(**stack, service, nic);
}
