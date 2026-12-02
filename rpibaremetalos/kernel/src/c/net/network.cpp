// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/network.h"

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "devices/wifi_chip.h"
#include "heaps.h"
#include "net/ring_network_interface.h"
#include "platform/platform_sw_rngs.h"
#include "services/stats_db/kernel_statistic_ids.h"
#include "services/stats_db/system_stats.h"
#include "task/io_doorbell.h"
#include "task/mutex.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/wait_queue.h"

namespace
{
    using minimaltcpip::arp_cache;
    using minimaltcpip::byte_buffer;
    using minimaltcpip::byte_view;
    using minimaltcpip::ipv4_address;
    using minimaltcpip::network_activity_listener;
    using minimaltcpip::network_interface;
    using minimaltcpip::network_stack;
    using minimaltcpip::stack_key;
    using minstd::chrono::duration_cast;
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;
    using system_stats::KernelStatisticId;
    using Counter = network_stack::counter;

    //  Frames taken from one interface before the others get a turn, and before the lock is let go.

    constexpr uint32_t RECEIVE_BATCH = 32;
    constexpr uint64_t IDLE_WAKE_MS = 1000;
    constexpr uint64_t RELEASE_POLL_MS = 20;

    minstd::unique_ptr<network_stack> stack;    //  from InitializeNetwork() on
    minstd::optional<minstd::reference_wrapper<RingNetworkInterface>> test_nic_interface;
    minstd::optional<minstd::reference_wrapper<RingNetworkInterface>> wifi_interface;
    task::Mutex stack_lock;                 //  every call into stack, apart from the atomic counter reads
    task::IODoorbell network_doorbell;
    task::WaitQueue waiters;                //  for Completions() to move: pings, lookups, UDP exchanges

    class Listener : public network_activity_listener
    {
    public:
        void activity() override
        {
            network_doorbell.Ring();
        }
    };

    Listener listener;

    uint64_t NowMs()
    {
        return static_cast<uint64_t>(duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count());
    }

    uint64_t NowUs()
    {
        return static_cast<uint64_t>(duration_cast<microseconds>(PhysicalTimer::Now().time_since_epoch()).count());
    }

    //  Runs 'action' on the stack under the lock, then wakes the waiters if it settled anything.

    template <typename Action>
    void WithStack(Action &&action)
    {
        uint32_t before;
        uint32_t after;

        {
            LockGuard guard(stack_lock);

            before = stack->completions();
            action();
            after = stack->completions();
        }

        if (after != before)
        {
            waiters.WakeAll();
        }
    }

    int64_t Dropped()
    {
        return static_cast<int64_t>(stack->count(Counter::IP_MALFORMED) + stack->count(Counter::IP_FRAGMENTS_DROPPED) +
                                    stack->count(Counter::IP_NOT_FOR_US) + stack->count(Counter::IP_UNKNOWN_PROTOCOLS));
    }

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_RECEIVED>
        ip_received("net", "ip_received", "IPv4 datagrams received by the stack",
                    []() { return static_cast<int64_t>(stack->count(Counter::IP_RECEIVED)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_SENT>
        ip_sent("net", "ip_sent", "IPv4 datagrams the stack handed to an interface",
                []() { return static_cast<int64_t>(stack->count(Counter::IP_SENT)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_DROPPED>
        ip_dropped("net", "ip_dropped", "IPv4 datagrams dropped: malformed, fragments, not for us, or an unknown protocol", Dropped);

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ARP_REQUESTS_SENT>
        arp_requests_sent("net", "arp_requests_sent", "ARP requests sent, retries included",
                          []() { return static_cast<int64_t>(stack->count(Counter::ARP_REQUESTS_SENT)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ARP_FAILURES>
        arp_failures("net", "arp_failures", "Addresses that never answered ARP",
                     []() { return static_cast<int64_t>(stack->count(Counter::ARP_FAILURES)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ICMP_ECHOES_ANSWERED>
        icmp_echoes_answered("net", "icmp_echoes_answered", "ICMP echo requests the kernel answered",
                             []() { return static_cast<int64_t>(stack->count(Counter::ICMP_ECHOES_ANSWERED)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ICMP_ECHO_REPLIES>
        icmp_echo_replies("net", "icmp_echo_replies", "ICMP echo replies to the kernel's pings",
                          []() { return static_cast<int64_t>(stack->count(Counter::ICMP_ECHO_REPLIES)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_UDP_SENT>
        udp_sent("net", "udp_sent", "UDP datagrams the stack sent: DHCP, DNS and kernel sockets",
                 []() { return static_cast<int64_t>(stack->count(Counter::UDP_SENT)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_UDP_RECEIVED>
        udp_received("net", "udp_received", "UDP datagrams received for the stack, malformed ones included",
                     []() { return static_cast<int64_t>(stack->count(Counter::UDP_RECEIVED)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_DHCP_LEASES>
        dhcp_leases("net", "dhcp_leases", "DHCP leases acquired",
                    []() { return static_cast<int64_t>(stack->count(Counter::DHCP_LEASES)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_DNS_QUERIES_SENT>
        dns_queries_sent("net", "dns_queries_sent", "DNS queries sent, retries included",
                         []() { return static_cast<int64_t>(stack->count(Counter::DNS_QUERIES_SENT)); });

    class NetworkTask : public Runnable
    {
    public:
        void Run() override
        {
            for (;;)
            {
                bool more = false;
                uint64_t next = network_stack::NO_DEADLINE;

                WithStack([&]()
                          {
                              for (uint32_t i = 0; i < network_stack::MAX_BINDINGS; i++)
                              {
                                  const network_stack::interface_result nic = stack->bound_interface(i);
                                  uint32_t taken = 0;

                                  while (nic && (taken < RECEIVE_BATCH))
                                  {
                                      const network_interface::receive_result received = nic->receive();

                                      if (!received)
                                      {
                                          break;
                                      }

                                      stack->input(*nic, **received, NowMs());
                                      taken++;
                                  }

                                  more = more || (taken == RECEIVE_BATCH);
                              }

                              stack->poll(NowMs());
                              next = stack->next_deadline(); });

                if (more)
                {
                    continue;
                }

                const uint64_t now = NowMs();
                const uint64_t wait_ms = (next <= now) ? 1 : ((next - now < IDLE_WAKE_MS) ? next - now : IDLE_WAKE_MS);

                network_doorbell.Wait(task::WaitReason::DEVICE, milliseconds(wait_ms));
            }
        }
    };

    NetworkTask network_task;
    //  Why a datagram didn't go: an address no host has, too long for the interface, or no way to it.

    UdpResultCode NotSent(network_stack::send_udp_result_code code)
    {
        switch (code)
        {
        case network_stack::send_udp_result_code::BAD_DESTINATION:
            return UdpResultCode::BAD_DESTINATION;
        case network_stack::send_udp_result_code::TOO_LONG:
            return UdpResultCode::TOO_LONG;
        default:
            return UdpResultCode::NO_ROUTE;
        }
    }

    RingNetworkInterfaceResult Registered(const minstd::optional<minstd::reference_wrapper<RingNetworkInterface>> &interface)
    {
        if (!interface)
        {
            return minstd::unexpected(NetworkResult::NO_SUCH_INTERFACE);
        }

        return interface->get();
    }

    //  The interface's stack state, read under the lock: NO_SUCH_INTERFACE or NOT_CONFIGURED when there is none.

    template <typename Result, typename Read>
    Result ReadBound(minstd::string_view name, Read &&read)
    {
        const NetworkInterfaceResult nic = FindNetworkInterface(name);

        if (!nic)
        {
            return minstd::unexpected(nic.error());
        }

        LockGuard guard(stack_lock);

        const auto value = read(*nic);

        if (!value)
        {
            return minstd::unexpected(NetworkResult::NOT_CONFIGURED);
        }

        return *value;
    }
} // namespace

bool InitializeNetwork()
{
    //  From the kernel's general generator, which isn't a secure source.  A secure one would change only this.

    byte_buffer<stack_key::LENGTH> random;

    while (random.remaining() > 0)
    {
        const uint64_t number = GetGeneralRNG()();

        random.append_be32(static_cast<uint32_t>(number >> 32));
        random.append_be32(static_cast<uint32_t>(number));
    }

    const stack_key::parse_result key = stack_key::from_bytes(random.view());

    if (!key)
    {
        LogError("The network stack's key was refused: %s\n", stack_key::to_string(key.error()).data());
        return false;
    }

    network_stack::create_result created = network_stack::create(__os_static_heap_resource, *key);

    if (!created)
    {
        LogError("The network stack could not be created: %s\n", network_stack::to_string(created.error()).data());
        return false;
    }

    stack = minstd::move(*created);

    RingNetworkInterface &test_nic = *static_new<RingNetworkInterface>(TEST_NIC_INTERFACE_NAME, ChannelId::TEST_NIC, DriverId::TEST_NIC,
                                                                       __os_dynamic_heap_resource);

    test_nic.Attach();
    RegisterNetworkInterface(test_nic);
    test_nic_interface = minstd::reference_wrapper<RingNetworkInterface>(test_nic);

    if (WiFiPresent())
    {
        RingNetworkInterface &wifi = *static_new<RingNetworkInterface>(WIFI_INTERFACE_NAME, ChannelId::WIFI, DriverId::WIFI, __os_dynamic_heap_resource);

        wifi.Attach(false);
        RegisterNetworkInterface(wifi);
        wifi_interface = minstd::reference_wrapper<RingNetworkInterface>(wifi);
    }

    return true;
}

RingNetworkInterfaceResult GetTestNicInterface()
{
    return Registered(test_nic_interface);
}

RingNetworkInterfaceResult GetWiFiInterface()
{
    return Registered(wifi_interface);
}

bool StartNetworkTask()
{
    if (task::GetTaskManager().ForkKernelTask(&network_task, task::TaskDefinition{"network"}).Failed())
    {
        LogError("The network task could not be started\n");
        return false;
    }

    return true;
}

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const network_stack::configuration &configuration)
{
    const NetworkInterfaceResult nic = FindNetworkInterface(name);
    bool bound = false;

    if (!nic)
    {
        return nic.error();
    }

    WithStack([&]()
              { bound = stack->bind(*nic, configuration, NowMs()); });

    if (!bound)
    {
        return NetworkResult::BAD_CONFIGURATION;
    }

    nic->set_activity_listener(listener);
    network_doorbell.Ring();

    return NetworkResult::SUCCESS;
}

NetworkResult StartDhcp(minstd::string_view name)
{
    const NetworkInterfaceResult nic = FindNetworkInterface(name);
    bool started = false;

    if (!nic)
    {
        return nic.error();
    }

    WithStack([&]()
              { started = stack->start_dhcp(*nic, NowMs()); });

    if (!started)
    {
        return NetworkResult::BAD_CONFIGURATION;
    }

    nic->set_activity_listener(listener);
    network_doorbell.Ring();

    return NetworkResult::SUCCESS;
}

NetworkResult DeconfigureNetworkInterface(minstd::string_view name)
{
    const NetworkInterfaceResult nic = FindNetworkInterface(name);
    const uint64_t give_up_ms = NowMs() + network_stack::MAX_RELEASE_WAIT_MS;
    bool unbound = false;

    if (!nic)
    {
        return nic.error();
    }

    //  The network task runs ARP meanwhile, so the lock isn't held across the wait.

    while (NowMs() < give_up_ms)
    {
        bool ready = false;

        WithStack([&]()
                  { ready = stack->prepare_release(*nic, NowMs()); });

        if (ready)
        {
            break;
        }

        network_doorbell.Ring();
        task::Task::GetTask().SleepFor(milliseconds(RELEASE_POLL_MS));
    }

    WithStack([&]()
              { unbound = stack->unbind(*nic, NowMs()); });

    if (!unbound)
    {
        return NetworkResult::NOT_CONFIGURED;
    }

    nic->clear_activity_listener();

    return NetworkResult::SUCCESS;
}

ConfigurationResult GetNetworkInterfaceConfiguration(minstd::string_view name)
{
    return ReadBound<ConfigurationResult>(name, [](const network_interface &nic)
                                          { return stack->configured(nic); });
}

DhcpStatusResult GetDhcpStatus(minstd::string_view name)
{
    return ReadBound<DhcpStatusResult>(name, [](const network_interface &nic)
                                       { return stack->dhcp(nic); });
}

AddressStatusResult GetAddressStatus(minstd::string_view name)
{
    return ReadBound<AddressStatusResult>(name, [](const network_interface &nic)
                                          { return stack->address_status(nic); });
}

NeighboursResult GetNeighbours(minstd::string_view name)
{
    return ReadBound<NeighboursResult>(name, [](const network_interface &nic)
                                       {
                                           const network_stack::neighbours_result cache = stack->neighbours(nic);
                                           minstd::optional<Neighbours> in_use;

                                           if (cache)
                                           {
                                               in_use = Neighbours();

                                               for (uint32_t i = 0; i < arp_cache::ENTRIES; i++)
                                               {
                                                   if (cache->at(i).state_ != arp_cache::entry_state::FREE)
                                                   {
                                                       in_use->entries_[in_use->count_++] = cache->at(i);
                                                   }
                                               }
                                           }

                                           return in_use; });
}

uint64_t GetNetworkCounter(network_stack::counter counter)
{
    return stack->count(counter);
}

PingResult Ping(ipv4_address destination, uint16_t sequence, size_t payload_length, milliseconds timeout)
{
    PingResult result = {network_stack::echo_state::FREE, ipv4_address(), 0, 0, 0};
    const uint64_t start_us = NowUs();
    const uint64_t deadline_us = start_us + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    network_stack::start_echo_result started = minstd::unexpected(network_stack::start_echo_result_code::NO_FREE_SLOT);

    WithStack([&]()
              { started = stack->start_echo(destination, sequence, payload_length, NowMs()); });

    if (!started)
    {
        return result;
    }

    const network_stack::echo_handle echo = *started;

    for (;;)
    {
        network_stack::echo_status status;
        uint32_t seen;
        uint64_t now_us;

        {
            LockGuard guard(stack_lock);

            status = stack->echo(echo);
            seen = stack->completions();
            now_us = NowUs();

            if ((status.state_ != network_stack::echo_state::WAITING) || (now_us >= deadline_us))
            {
                stack->finish_echo(echo);
            }
        }

        if (status.state_ != network_stack::echo_state::WAITING)
        {
            result.state_ = status.state_;
            result.responder_ = status.responder_;
            result.error_type_ = status.error_type_;
            result.error_code_ = status.error_code_;
            result.round_trip_us_ = now_us - start_us;
            return result;
        }

        if (now_us >= deadline_us)
        {
            result.state_ = network_stack::echo_state::WAITING;
            return result;
        }

        waiters.Wait([&]()
                          { return stack->completions() != seen; },
                          task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }
}

network_stack::lookup_status Resolve(minstd::string_view name, milliseconds timeout)
{
    const uint64_t deadline_us = NowUs() + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    network_stack::start_lookup_result started = minstd::unexpected(minstd::simple_success_or_failure::FAILURE);

    WithStack([&]()
              { started = stack->start_lookup(name, NowMs()); });

    if (!started)
    {
        return network_stack::lookup_status();
    }

    const network_stack::lookup_handle lookup = *started;

    network_doorbell.Ring();

    for (;;)
    {
        network_stack::lookup_status status;
        uint32_t seen;
        uint64_t now_us;

        {
            LockGuard guard(stack_lock);

            status = stack->lookup(lookup);
            seen = stack->completions();
            now_us = NowUs();

            if ((status.state_ != network_stack::lookup_state::WAITING) || (now_us >= deadline_us))
            {
                stack->finish_lookup(lookup);
            }
        }

        if ((status.state_ != network_stack::lookup_state::WAITING) || (now_us >= deadline_us))
        {
            return status;
        }

        waiters.Wait([&]()
                     { return stack->completions() != seen; },
                     task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }
}

UdpReplyResult UdpExchange(ipv4_address destination, uint16_t port, byte_view request, milliseconds timeout)
{
    const uint64_t deadline_us = NowUs() + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    network_stack::open_udp_result opened = minstd::unexpected(network_stack::open_udp_result_code::NO_FREE_SOCKET);
    network_stack::send_udp_result sent = minstd::unexpected(network_stack::send_udp_result_code::NO_SOCKET);

    WithStack([&]()
              {
                  opened = stack->open_udp(0);

                  if (opened)
                  {
                      sent = stack->send_udp(*opened, {.ip_address_ = destination, .port_ = port}, request, NowMs());
                  } });

    if (!opened)
    {
        return minstd::unexpected(UdpResultCode::NO_SOCKET);
    }

    const network_stack::udp_socket_handle socket = *opened;

    UdpReplyResult result = minstd::unexpected(sent ? UdpResultCode::TIMED_OUT : NotSent(sent.result_code()));

    //  Datagrams from anywhere else are read and dropped.

    while (sent)
    {
        uint32_t seen;
        uint64_t now_us;
        bool replied = false;
        bool refused = false;

        {
            LockGuard guard(stack_lock);

            while (!replied)
            {
                const network_stack::receive_udp_result received = stack->receive_udp(socket);

                if (!received)
                {
                    break;
                }

                replied = (received->source_.ip_address_ == destination) && (received->source_.port_ == port);

                if (replied)
                {
                    result = received->payload_;
                }
            }

            if (!replied)
            {
                const network_stack::udp_error_result error = stack->take_udp_error(socket);

                refused = error && (error->destination_.ip_address_ == destination) && (error->destination_.port_ == port);
            }

            seen = stack->completions();
            now_us = NowUs();
        }

        if (refused)
        {
            result = minstd::unexpected(UdpResultCode::UNREACHABLE);
            break;
        }

        if (replied || (now_us >= deadline_us))
        {
            break;
        }

        waiters.Wait([&]()
                     { return stack->completions() != seen; },
                     task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }

    WithStack([&]()
              { stack->close_udp(socket); });

    return result;
}

UdpBlastResult UdpBlast(ipv4_address destination, uint16_t port, size_t length, milliseconds duration)
{
    UdpBlastResult result = {UdpResultCode::NO_ROUTE, 0, 0, 0};
    network_stack::open_udp_result opened = minstd::unexpected(network_stack::open_udp_result_code::NO_FREE_SOCKET);
    UdpPayload payload;

    payload.append_zeros(length);

    //  A datagram for a next hop still resolving would be held, then dropped once the few held datagrams fill.

    const PingResult resolved = Ping(destination, 0, 0, milliseconds(network_stack::HOLD_MS + 500));

    if ((resolved.state_ == network_stack::echo_state::NO_ROUTE) || (resolved.state_ == network_stack::echo_state::UNRESOLVED) ||
        (resolved.state_ == network_stack::echo_state::NOT_SENT))
    {
        return result;
    }

    WithStack([&]()
              { opened = stack->open_udp(0); });

    if (!opened)
    {
        result.state_ = UdpResultCode::NO_SOCKET;
        return result;
    }

    const network_stack::udp_socket_handle socket = *opened;

    const uint64_t start_us = NowUs();
    const uint64_t deadline_us = start_us + static_cast<uint64_t>(duration_cast<microseconds>(duration).count());

    result.state_ = UdpResultCode::SUCCESS;

    while (NowUs() < deadline_us)
    {
        network_stack::send_udp_result sent;
        bool refused = false;

        WithStack([&]()
                  {
                      const uint64_t failures = stack->count(Counter::TRANSMIT_FAILURES);

                      sent = stack->send_udp(socket, {.ip_address_ = destination, .port_ = port}, payload.view(), NowMs());
                      refused = (stack->count(Counter::TRANSMIT_FAILURES) != failures); });

        if (!sent)
        {
            result.state_ = NotSent(sent.result_code());
            break;
        }

        if (refused)
        {
            result.full_waits_++;
            task::Task::GetTask().SleepFor(milliseconds(1));
        }
        else
        {
            result.datagrams_++;
        }
    }

    result.elapsed_us_ = NowUs() - start_us;

    WithStack([&]()
              { stack->close_udp(socket); });

    return result;
}

minstd::string_view ToString(UdpResultCode result)
{
    switch (result)
    {
    case UdpResultCode::SUCCESS:
        return "success";
    case UdpResultCode::TIMED_OUT:
        return "timed out";
    case UdpResultCode::NO_ROUTE:
        return "no route";
    case UdpResultCode::NO_SOCKET:
        return "no socket free";
    case UdpResultCode::BAD_DESTINATION:
        return "not a host's address";
    case UdpResultCode::TOO_LONG:
        return "too long for the interface";
    case UdpResultCode::UNREACHABLE:
        return "unreachable";
    }

    return "unknown";
}

minstd::string_view ToString(NetworkResult result)
{
    switch (result)
    {
    case NetworkResult::SUCCESS:
        return "success";
    case NetworkResult::NO_SUCH_INTERFACE:
        return "no such interface";
    case NetworkResult::BAD_CONFIGURATION:
        return "bad configuration";
    case NetworkResult::NOT_CONFIGURED:
        return "not configured";
    }

    return "unknown";
}
