// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The network service: serves the network channel (network.h) with a TCP/IP stack on the packet rings of the NICs' drivers.

#include <string.h>

#include <algorithm>
#include <utility>

#include <minimaltcpip.h>
#include <sha2.h>

#include "client_scopes.h"
#include "heaps.h"
#include "network_rights.h"
#include "network_state_layout.h"
#include "passed_state.h"
#include "ring_interface.h"
#include "socket_service.h"
#include "start_information.h"
#include "system_calls.h"
#include "user_statistics.h"
#include "wifi.h"

namespace
{
    //  Since this process started.

    USER_COUNTER_STATISTIC(frames_sent, USER_STATISTIC_PUBLIC, 1, "net", "frames_sent", "Frames handed to the NIC drivers", 0);
    USER_COUNTER_STATISTIC(frames_received, USER_STATISTIC_PUBLIC, 2, "net", "frames_received", "Frames taken from the NIC drivers", 0);
    USER_COUNTER_STATISTIC(transmit_drops, USER_STATISTIC_PUBLIC, 3, "net", "transmit_drops", "Frames not sent: the link was down or the transmit ring full", 0);
    USER_COUNTER_STATISTIC(protocol_errors, USER_STATISTIC_PUBLIC, 4, "net", "protocol_errors", "NIC drivers restarted for breaking the packet ring protocol", 0);
    USER_COUNTER_STATISTIC(ip_received, USER_STATISTIC_PUBLIC, 5, "net", "ip_received", "IP datagrams received", 0);
    USER_COUNTER_STATISTIC(ip_sent, USER_STATISTIC_PUBLIC, 6, "net", "ip_sent", "IP datagrams handed to an interface", 0);
    USER_COUNTER_STATISTIC(ip_dropped, USER_STATISTIC_PUBLIC, 7, "net", "ip_dropped", "IP datagrams dropped: malformed, not for us, or an unknown protocol", 0);
    USER_COUNTER_STATISTIC(arp_requests_sent, USER_STATISTIC_PUBLIC, 8, "net", "arp_requests_sent", "ARP requests sent, retries included", 0);
    USER_COUNTER_STATISTIC(arp_failures, USER_STATISTIC_PUBLIC, 9, "net", "arp_failures", "Addresses that never answered ARP", 0);
    USER_COUNTER_STATISTIC(icmp_echoes_answered, USER_STATISTIC_PUBLIC, 10, "net", "icmp_echoes_answered", "ICMP echo requests answered", 0);
    USER_COUNTER_STATISTIC(icmp_echo_replies, USER_STATISTIC_PUBLIC, 11, "net", "icmp_echo_replies", "ICMP echo replies to our pings", 0);
    USER_COUNTER_STATISTIC(udp_sent, USER_STATISTIC_PUBLIC, 12, "net", "udp_sent", "UDP datagrams sent: DHCP, DNS and sockets", 0);
    USER_COUNTER_STATISTIC(udp_received, USER_STATISTIC_PUBLIC, 13, "net", "udp_received", "UDP datagrams received, malformed ones included", 0);
    USER_COUNTER_STATISTIC(dhcp_leases, USER_STATISTIC_PUBLIC, 14, "net", "dhcp_leases", "DHCP leases acquired", 0);
    USER_COUNTER_STATISTIC(dns_queries_sent, USER_STATISTIC_PUBLIC, 15, "net", "dns_queries_sent", "DNS queries sent, retries included", 0);

    using minimaltcpip::milliseconds;
    using minimaltcpip::network_stack;
    using minimaltcpip::stack_key;
    using minimaltcpip::stack_time;
    using minstd::byte_view;

    //  Not 0, which waits forever.

    constexpr uint64_t POLL_US = 1;

    //  Before the kernel says again to hand over, or that the swap is off.

    constexpr uint64_t HAND_OVER_RETRY_US = 10000;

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
#ifdef WITH_TESTS
        {.argument_ = NETWORK_ARGUMENT_TEST_NIC, .name_ = "tnic0", .channel_ = CHANNEL_NAME_TEST_NIC},
#endif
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
        explicit EventLoop(uint64_t argument)
            : argument_(argument)
        {
        }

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

        //  What the service that this one replaces passed on, if there was one.  With every NIC added, before Run().

        void TakeOver(SocketService &service)
        {
            StateTaker passed;

            if (!passed.HasMore())
            {
                return;
            }

            if (!TakeLinks(passed) || !service.Restore(passed))
            {
                sc_Write("network service: what the old service passed on was not understood, so its connections are lost\n");
            }

            //  Now, or the stack's first frames would be lost.

            for (uint32_t i = 0; i < nic_count_; i++)
            {
                (void)nics_[i]->get().Look();
            }
        }

        [[noreturn]] void Run(network_stack &stack, SocketService &service)
        {
            service_ = minstd::reference_wrapper<SocketService>(service);
            stack_ = minstd::reference_wrapper<network_stack>(stack);

            //  The kernel hears of this process, so that it tells it the interfaces' settings.

            service.InterfaceChanged();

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
        const uint64_t argument_;           //  names the NICs, so both services have the same ones in the same order
        uint32_t channel_ = 0;
        uint8_t *page_ = nullptr;
        minstd::optional<minstd::reference_wrapper<SocketService>> service_;
        minstd::optional<minstd::reference_wrapper<network_stack>> stack_;
        minstd::array<minstd::optional<minstd::reference_wrapper<RingInterface>>, MAX_NICS> nics_;
        uint32_t nic_count_ = 0;

        bool rung_ = false;
        bool received_ = false;
        int length_ = CHANNEL_TIMED_OUT;
        ChannelRequest from_ = {};
        ScopesOfClients<NetworkRights, 16> clients_;

        void Receive(uint64_t timeout_us)
        {
            for (uint32_t i = 0; i < nic_count_; i++)
            {
                nics_[i]->get().Flush();
            }

            service_->get().TakeEvents([this](uint32_t client) { Tell(client); });
            PublishStatistics();

            length_ = sc_ChannelReceiveFrom(channel_, timeout_us, &from_);
            received_ = true;
        }

        bool TakeLinks(minimaltcpip::state_source &passed)
        {
            minimaltcpip::state_reader archive(passed);
            uint32_t layout = 0;
            uint64_t argument = 0;
            minstd::array<RingInterface::LinkState, MAX_NICS> links;

            archive(layout, argument);
            archive.require((layout == NETWORK_STATE_LAYOUT) && (argument == argument_));
            archive(links);

            for (uint32_t i = 0; archive.ok() && (i < nic_count_); i++)
            {
                nics_[i]->get().Resume(links[i]);
            }

            return archive.ok();
        }

        //  Returns if the swap is called off, or the state can't be passed on: then this serves on, and the kernel calls the swap off.

        void HandOver(SocketService &service)
        {
            StatePasser passer;
            minimaltcpip::state_writer archive(passer);
            minstd::array<RingInterface::LinkState, MAX_NICS> links;

            for (uint32_t i = 0; i < nic_count_; i++)
            {
                links[i] = nics_[i]->get().Link();
            }

            archive(uint32_t{NETWORK_STATE_LAYOUT}, argument_, links);
            service.Save(passer);

            for (uint32_t i = 0; i < nic_count_; i++)
            {
                nics_[i]->get().Flush();
            }

            if (passer.Finish())
            {
                sc_ProgramHandOver();
            }
            else
            {
                sc_Sleep(HAND_OVER_RETRY_US);
            }
        }

        void PublishStatistics()
        {
            using counter = network_stack::counter;

            uint64_t sent = 0;
            uint64_t received = 0;
            uint64_t drops = 0;
            uint64_t errors = 0;

            for (uint32_t i = 0; i < nic_count_; i++)
            {
                const RingInterface &nic = nics_[i]->get();

                sent += nic.counters().frames_sent_;
                received += nic.counters().frames_received_;
                drops += nic.TransmitDrops();
                errors += nic.ProtocolErrors();
            }

            const auto count = [this](counter which) { return stack_->get().count(which); };
            const auto publish = [](UserStatisticDescriptor &statistic, uint64_t value) { UserGaugeSet(&statistic, static_cast<int64_t>(value)); };

            publish(frames_sent, sent);
            publish(frames_received, received);
            publish(transmit_drops, drops);
            publish(protocol_errors, errors);
            publish(ip_received, count(counter::IP_RECEIVED));
            publish(ip_sent, count(counter::IP_SENT));
            publish(ip_dropped, count(counter::IP_MALFORMED) + count(counter::IP_FRAGMENTS_DROPPED) + count(counter::IP_NOT_FOR_US) + count(counter::IP_UNKNOWN_PROTOCOLS));
            publish(arp_requests_sent, count(counter::ARP_REQUESTS_SENT));
            publish(arp_failures, count(counter::ARP_FAILURES));
            publish(icmp_echoes_answered, count(counter::ICMP_ECHOES_ANSWERED));
            publish(icmp_echo_replies, count(counter::ICMP_ECHO_REPLIES));
            publish(udp_sent, count(counter::UDP_SENT));
            publish(udp_received, count(counter::UDP_RECEIVED));
            publish(dhcp_leases, count(counter::DHCP_LEASES));
            publish(dns_queries_sent, count(counter::DNS_QUERIES_SENT));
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
                clients_.Forget(from_.client);
            }
            else if (length_ == CHANNEL_QUIESCE)
            {
                HandOver(service);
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
                reply = service.Serve(from_.client, clients_.Of(channel_, from_.client), request, from_.data_length);
            }

            memcpy(page_ + CHANNEL_REPLY_OFFSET, &reply, sizeof(reply));
            sc_ChannelReply(channel_, sizeof(reply), reply.length);
        }
    };

    //  Each way: a connection moves at most one window each round trip.  256 KB carries 21 Mbit/s over 100 ms; 64 KB, on a Pi 3,
    //      which may have only 512 MB, 26 Mbit/s over 20 ms.

    minimaltcpip::tcp_buffer_sizes TcpBufferSizes(uint32_t board_type)
    {
        const uint32_t size = (board_type == PI_3) ? 64 * 1024 : 256 * 1024;

        return {.send_ = size, .receive_ = size};
    }
} // namespace

extern "C" int main(const StartInformation *start)
{
    if (sc_ProgramTakeOver() != PROGRAM_SUCCESS)
    {
        Fail("it could not take over");
    }

    const Secrets secrets(*start);
    const stack_key::parse_result key = stack_key::from_bytes(secrets.key_.view());

    static EventLoop loop(start->argument_);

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

        const int connected = nic.Connect(NICS[i].channel_);

        //  A channel that isn't the system's is there only once the card has its driver.

        if (connected == CHANNEL_NO_SERVER)
        {
            nics[i].reset();
            sc_Write("network service: a NIC has no driver on the card, and is left out\n");
            continue;
        }

        if (connected != CHANNEL_SUCCESS)
        {
            Fail("a NIC's channel refused it");
        }

        if (!service.AddInterface(nic))
        {
            Fail("the stack took no interface");
        }

        loop.Add(nic);
    }

    loop.TakeOver(service);
    loop.Run(**stack, service);
}
