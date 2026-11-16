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
    using minstd::chrono::duration_cast;
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;
    using system_stats::KernelStatisticId;
    using Counter = NetworkStack::Counter;

    //  Frames taken from one interface before the others get a turn, and before the lock is let go.

    constexpr uint32_t RECEIVE_BATCH = 32;
    constexpr uint64_t IDLE_WAKE_MS = 1000;

    NetworkStack stack;
    RingNetworkInterface *wifi_interface = nullptr;
    task::Mutex stack_lock;                 //  every call into stack, apart from the atomic counter reads
    task::IODoorbell network_doorbell;
    task::WaitQueue waiters;                //  for Completions() to move: pings, lookups, UDP exchanges
    uint8_t receive_buffer[ETHERNET_MAX_FRAME];

    class Listener : public NetworkActivityListener
    {
    public:
        void Activity() override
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

            before = stack.Completions();
            action();
            after = stack.Completions();
        }

        if (after != before)
        {
            waiters.WakeAll();
        }
    }

    int64_t Dropped()
    {
        return static_cast<int64_t>(stack.Count(Counter::IP_MALFORMED) + stack.Count(Counter::IP_FRAGMENTS_DROPPED) +
                                    stack.Count(Counter::IP_NOT_FOR_US) + stack.Count(Counter::IP_UNKNOWN_PROTOCOLS));
    }

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_RECEIVED>
        ip_received("net", "ip_received", "IPv4 datagrams received by the stack",
                    []() { return static_cast<int64_t>(stack.Count(Counter::IP_RECEIVED)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_SENT>
        ip_sent("net", "ip_sent", "IPv4 datagrams the stack handed to an interface",
                []() { return static_cast<int64_t>(stack.Count(Counter::IP_SENT)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_DROPPED>
        ip_dropped("net", "ip_dropped", "IPv4 datagrams dropped: malformed, fragments, not for us, or an unknown protocol", Dropped);

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ARP_REQUESTS_SENT>
        arp_requests_sent("net", "arp_requests_sent", "ARP requests sent, retries included",
                          []() { return static_cast<int64_t>(stack.Count(Counter::ARP_REQUESTS_SENT)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ARP_FAILURES>
        arp_failures("net", "arp_failures", "Addresses that never answered ARP",
                     []() { return static_cast<int64_t>(stack.Count(Counter::ARP_FAILURES)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ICMP_ECHOES_ANSWERED>
        icmp_echoes_answered("net", "icmp_echoes_answered", "ICMP echo requests the kernel answered",
                             []() { return static_cast<int64_t>(stack.Count(Counter::ICMP_ECHOES_ANSWERED)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_ICMP_ECHO_REPLIES>
        icmp_echo_replies("net", "icmp_echo_replies", "ICMP echo replies to the kernel's pings",
                          []() { return static_cast<int64_t>(stack.Count(Counter::ICMP_ECHO_REPLIES)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_UDP_SENT>
        udp_sent("net", "udp_sent", "UDP datagrams the stack sent: DHCP, DNS and kernel sockets",
                 []() { return static_cast<int64_t>(stack.Count(Counter::UDP_SENT)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_UDP_RECEIVED>
        udp_received("net", "udp_received", "UDP datagrams received for the stack, malformed ones included",
                     []() { return static_cast<int64_t>(stack.Count(Counter::UDP_RECEIVED)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_DHCP_LEASES>
        dhcp_leases("net", "dhcp_leases", "DHCP leases acquired",
                    []() { return static_cast<int64_t>(stack.Count(Counter::DHCP_LEASES)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_DNS_QUERIES_SENT>
        dns_queries_sent("net", "dns_queries_sent", "DNS queries sent, retries included",
                         []() { return static_cast<int64_t>(stack.Count(Counter::DNS_QUERIES_SENT)); });

    class NetworkTask : public Runnable
    {
    public:
        void Run() override
        {
            for (;;)
            {
                bool more = false;
                uint64_t next = NetworkStack::NO_DEADLINE;

                WithStack([&]()
                          {
                              for (uint32_t i = 0; i < NetworkStack::MAX_BINDINGS; i++)
                              {
                                  NetworkInterface *nic = stack.BoundInterface(i);
                                  size_t length = 0;
                                  uint32_t taken = 0;

                                  while ((nic != nullptr) && (taken < RECEIVE_BATCH) && nic->Receive(receive_buffer, sizeof(receive_buffer), length))
                                  {
                                      stack.Input(*nic, receive_buffer, length, NowMs());
                                      taken++;
                                  }

                                  more = more || (taken == RECEIVE_BATCH);
                              }

                              stack.Poll(NowMs());
                              next = stack.NextDeadline(); });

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
} // namespace

void InitializeNetwork()
{
    RingNetworkInterface *test_nic = static_new<RingNetworkInterface>(TEST_NIC_INTERFACE_NAME, ChannelId::TEST_NIC, DriverId::TEST_NIC);

    test_nic->Attach();
    RegisterNetworkInterface(*test_nic);

    if (WiFiPresent())
    {
        wifi_interface = static_new<RingNetworkInterface>(WIFI_INTERFACE_NAME, ChannelId::WIFI, DriverId::WIFI);
        wifi_interface->Attach(false);
        RegisterNetworkInterface(*wifi_interface);
    }
}

RingNetworkInterface *GetWiFiInterface()
{
    return wifi_interface;
}

bool StartNetworkTask()
{
    stack.Seed(GetGeneralRNG()());

    if (task::GetTaskManager().ForkKernelTask(&network_task, task::TaskDefinition{"network"}).Failed())
    {
        LogError("The network task could not be started\n");
        return false;
    }

    return true;
}

NetworkResult ConfigureNetworkInterface(const char *name, const NetworkStack::Configuration &configuration)
{
    NetworkInterface *nic = FindNetworkInterface(name);
    bool bound = false;

    if (nic == nullptr)
    {
        return NetworkResult::NO_SUCH_INTERFACE;
    }

    WithStack([&]()
              { bound = stack.Bind(*nic, configuration); });

    if (!bound)
    {
        return NetworkResult::BAD_CONFIGURATION;
    }

    nic->SetActivityListener(&listener);

    return NetworkResult::SUCCESS;
}

NetworkResult StartDhcp(const char *name)
{
    NetworkInterface *nic = FindNetworkInterface(name);
    bool started = false;

    if (nic == nullptr)
    {
        return NetworkResult::NO_SUCH_INTERFACE;
    }

    WithStack([&]()
              { started = stack.StartDhcp(*nic, NowMs()); });

    if (!started)
    {
        return NetworkResult::BAD_CONFIGURATION;
    }

    nic->SetActivityListener(&listener);
    network_doorbell.Ring();

    return NetworkResult::SUCCESS;
}

NetworkResult DeconfigureNetworkInterface(const char *name)
{
    NetworkInterface *nic = FindNetworkInterface(name);
    bool unbound = false;

    if (nic == nullptr)
    {
        return NetworkResult::NO_SUCH_INTERFACE;
    }

    WithStack([&]()
              { unbound = stack.Unbind(*nic); });

    if (!unbound)
    {
        return NetworkResult::NOT_CONFIGURED;
    }

    nic->SetActivityListener(nullptr);

    return NetworkResult::SUCCESS;
}

bool GetNetworkInterfaceConfiguration(const char *name, NetworkStack::Configuration &configuration)
{
    NetworkInterface *nic = FindNetworkInterface(name);

    if (nic == nullptr)
    {
        return false;
    }

    LockGuard guard(stack_lock);

    return stack.Configured(*nic, configuration);
}

bool GetDhcpStatus(const char *name, NetworkStack::DhcpStatus &status)
{
    NetworkInterface *nic = FindNetworkInterface(name);

    if (nic == nullptr)
    {
        return false;
    }

    LockGuard guard(stack_lock);

    return stack.Dhcp(*nic, status);
}

uint32_t GetNeighbours(const char *name, ArpCache::Entry *entries, uint32_t capacity)
{
    NetworkInterface *nic = FindNetworkInterface(name);
    uint32_t count = 0;

    if (nic == nullptr)
    {
        return 0;
    }

    LockGuard guard(stack_lock);

    const ArpCache *neighbours = stack.Neighbours(*nic);

    for (uint32_t i = 0; (neighbours != nullptr) && (i < ArpCache::ENTRIES) && (count < capacity); i++)
    {
        if (neighbours->At(i).state != ArpCache::State::FREE)
        {
            entries[count++] = neighbours->At(i);
        }
    }

    return count;
}

uint64_t GetNetworkCounter(NetworkStack::Counter counter)
{
    return stack.Count(counter);
}

PingResult Ping(IPv4Address destination, uint16_t sequence, size_t payload_length, milliseconds timeout)
{
    PingResult result = {NetworkStack::EchoState::FREE, IPv4Address(), 0, 0, 0};
    const uint64_t start_us = NowUs();
    const uint64_t deadline_us = start_us + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    int32_t slot = -1;

    WithStack([&]()
              { slot = stack.StartEcho(destination, sequence, payload_length, NowMs()); });

    if (slot < 0)
    {
        return result;
    }

    for (;;)
    {
        NetworkStack::EchoStatus status;
        uint32_t seen;
        uint64_t now_us;

        {
            LockGuard guard(stack_lock);

            status = stack.Echo(slot);
            seen = stack.Completions();
            now_us = NowUs();

            if ((status.state != NetworkStack::EchoState::WAITING) || (now_us >= deadline_us))
            {
                stack.FinishEcho(slot);
            }
        }

        if (status.state != NetworkStack::EchoState::WAITING)
        {
            result.state = status.state;
            result.responder = status.responder;
            result.error_type = status.error_type;
            result.error_code = status.error_code;
            result.round_trip_us = now_us - start_us;
            return result;
        }

        if (now_us >= deadline_us)
        {
            result.state = NetworkStack::EchoState::WAITING;
            return result;
        }

        waiters.Wait([&]()
                          { return stack.Completions() != seen; },
                          task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }
}

ResolveResult Resolve(const char *name, milliseconds timeout)
{
    ResolveResult result = {NetworkStack::LookupState::FREE, IPv4Address(), false, 0};
    const uint64_t deadline_us = NowUs() + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    int32_t slot = -1;

    WithStack([&]()
              { slot = stack.StartLookup(name, NowMs()); });

    if (slot < 0)
    {
        return result;
    }

    network_doorbell.Ring();

    for (;;)
    {
        NetworkStack::LookupStatus status;
        uint32_t seen;
        uint64_t now_us;

        {
            LockGuard guard(stack_lock);

            status = stack.Lookup(slot);
            seen = stack.Completions();
            now_us = NowUs();

            if ((status.state != NetworkStack::LookupState::WAITING) || (now_us >= deadline_us))
            {
                stack.FinishLookup(slot);
            }
        }

        if ((status.state != NetworkStack::LookupState::WAITING) || (now_us >= deadline_us))
        {
            result.state = status.state;
            result.address = status.address;
            result.cached = status.cached;
            result.queries = status.queries;
            return result;
        }

        waiters.Wait([&]()
                     { return stack.Completions() != seen; },
                     task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }
}

UdpExchangeResult UdpExchange(IPv4Address destination, uint16_t port, const uint8_t *request, size_t length, uint8_t *reply,
                              size_t capacity, size_t &reply_length, milliseconds timeout)
{
    const uint64_t deadline_us = NowUs() + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    int32_t socket = -1;
    bool sent = false;

    WithStack([&]()
              {
                  socket = stack.OpenUdp(0);
                  sent = (socket >= 0) && stack.SendUdp(socket, destination, port, request, length, NowMs()); });

    if (socket < 0)
    {
        return UdpExchangeResult::NO_SOCKET;
    }

    UdpExchangeResult result = sent ? UdpExchangeResult::TIMED_OUT : UdpExchangeResult::NO_ROUTE;

    //  Datagrams from anywhere else are read and dropped.

    while (sent)
    {
        uint32_t seen;
        uint64_t now_us;
        bool replied = false;

        {
            LockGuard guard(stack_lock);

            IPv4Address source;
            uint16_t source_port = 0;

            while (!replied && stack.ReceiveUdp(socket, reply, capacity, reply_length, source, source_port))
            {
                replied = (source == destination) && (source_port == port);
            }

            seen = stack.Completions();
            now_us = NowUs();
        }

        if (replied)
        {
            result = UdpExchangeResult::REPLIED;
            break;
        }

        if (now_us >= deadline_us)
        {
            break;
        }

        waiters.Wait([&]()
                     { return stack.Completions() != seen; },
                     task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }

    WithStack([&]()
              { stack.CloseUdp(socket); });

    return result;
}

UdpBlastResult UdpBlast(IPv4Address destination, uint16_t port, size_t length, milliseconds duration)
{
    static const uint8_t payload[NetworkStack::MAX_UDP_PAYLOAD] = {};

    UdpBlastResult result = {UdpExchangeResult::NO_ROUTE, 0, 0, 0};
    int32_t socket = -1;

    length = (length < sizeof(payload)) ? length : sizeof(payload);

    //  A datagram for a next hop still resolving would be held, then dropped once the few held frames fill.

    const PingResult resolved = Ping(destination, 0, 0, milliseconds(NetworkStack::HOLD_MS + 500));

    if ((resolved.state == NetworkStack::EchoState::NO_ROUTE) || (resolved.state == NetworkStack::EchoState::UNRESOLVED) ||
        (resolved.state == NetworkStack::EchoState::NOT_SENT))
    {
        return result;
    }

    WithStack([&]()
              { socket = stack.OpenUdp(0); });

    if (socket < 0)
    {
        result.state = UdpExchangeResult::NO_SOCKET;
        return result;
    }

    const uint64_t start_us = NowUs();
    const uint64_t deadline_us = start_us + static_cast<uint64_t>(duration_cast<microseconds>(duration).count());

    result.state = UdpExchangeResult::REPLIED;

    while (NowUs() < deadline_us)
    {
        bool sent = false;
        bool refused = false;

        WithStack([&]()
                  {
                      const uint64_t failures = stack.Count(Counter::TRANSMIT_FAILURES);

                      sent = stack.SendUdp(socket, destination, port, payload, length, NowMs());
                      refused = (stack.Count(Counter::TRANSMIT_FAILURES) != failures); });

        if (!sent)
        {
            result.state = UdpExchangeResult::NO_ROUTE;
            break;
        }

        if (refused)
        {
            result.full_waits++;
            task::Task::GetTask().SleepFor(milliseconds(1));
        }
        else
        {
            result.datagrams++;
        }
    }

    result.elapsed_us = NowUs() - start_us;

    WithStack([&]()
              { stack.CloseUdp(socket); });

    return result;
}

const char *ToString(UdpExchangeResult result)
{
    switch (result)
    {
    case UdpExchangeResult::REPLIED:
        return "replied";
    case UdpExchangeResult::TIMED_OUT:
        return "timed out";
    case UdpExchangeResult::NO_ROUTE:
        return "no route";
    case UdpExchangeResult::NO_SOCKET:
        return "no socket free";
    }

    return "unknown";
}

const char *ToString(NetworkResult result)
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
