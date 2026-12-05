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

#include <array>

namespace
{
    using minimaltcpip::arp_cache;
    using minimaltcpip::binding;
    using minimaltcpip::byte_buffer;
    using minimaltcpip::byte_view;
    using minimaltcpip::ipv4_address;
    using minimaltcpip::network_activity_listener;
    using minimaltcpip::network_interface;
    using minimaltcpip::network_stack;
    using minimaltcpip::stack_key;
    using minimaltcpip::udp_socket;
    using minstd::chrono::duration_cast;
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;
    using system_stats::KernelStatisticId;
    using Counter = network_stack::counter;
    using BindCode = network_stack::bind_result_code;
    using BindingCode = network_stack::binding_result_code;

    //  Frames taken from one interface before the others get a turn, and before the lock is let go.

    constexpr uint32_t RECEIVE_BATCH = 32;
    constexpr milliseconds IDLE_WAKE(1000);

    minstd::unique_ptr<network_stack> stack;    //  from InitializeNetwork() on
    minstd::optional<minstd::reference_wrapper<RingNetworkInterface>> test_nic_interface;
    minstd::optional<minstd::reference_wrapper<RingNetworkInterface>> wifi_interface;
    task::Mutex stack_lock;                 //  every call into stack, apart from the atomic counter reads

    //  Each configured interface's binding, at its index in the interface registry; under stack_lock.

    minstd::array<minstd::optional<binding>, minimaltcpip::network_stack_limits::MAX_NETWORK_INTERFACES> bindings;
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
                minimaltcpip::stack_time next = minimaltcpip::NO_DEADLINE;

                WithStack([&]()
                          {
                              for (uint32_t i = 0; i < NetworkInterfaceCount(); i++)
                              {
                                  const NetworkInterfaceResult nic = GetNetworkInterface(i);
                                  uint32_t taken = 0;

                                  while (bindings[i] && (taken < RECEIVE_BATCH))
                                  {
                                      const network_interface::receive_result received = nic->receive();

                                      if (!received)
                                      {
                                          break;
                                      }

                                      stack->input(*nic, **received, StackNow());
                                      taken++;
                                  }

                                  more = more || (taken == RECEIVE_BATCH);
                              }

                              stack->poll(StackNow());
                              next = stack->next_deadline(); });

                if (more)
                {
                    continue;
                }

                const minimaltcpip::stack_time now = StackNow();
                const milliseconds wait = (next <= now) ? milliseconds(1) : ((next - now < IDLE_WAKE) ? next - now : IDLE_WAKE);

                network_doorbell.Wait(task::WaitReason::DEVICE, wait);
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
        case network_stack::send_udp_result_code::NOT_SENT:
            return UdpResultCode::NOT_SENT;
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

    using InterfaceIndexResult = minstd::value_result<NetworkResult, uint32_t>;

    InterfaceIndexResult FindInterfaceIndex(minstd::string_view name)
    {
        for (uint32_t i = 0; i < NetworkInterfaceCount(); i++)
        {
            if (minstd::string_view(GetNetworkInterface(i)->name()) == name)
            {
                return i;
            }
        }

        return minstd::unexpected(NetworkResult::NO_SUCH_INTERFACE);
    }

    NetworkResult FromBindCode(BindCode code)
    {
        switch (code)
        {
        case BindCode::SUCCESS:
            return NetworkResult::SUCCESS;
        case BindCode::BAD_PREFIX:
            return NetworkResult::BAD_PREFIX;
        case BindCode::BAD_ADDRESS:
            return NetworkResult::BAD_ADDRESS;
        case BindCode::BAD_GATEWAY:
            return NetworkResult::BAD_GATEWAY;
        case BindCode::BAD_DNS_SERVER:
            return NetworkResult::BAD_DNS_SERVER;
        case BindCode::ALREADY_BOUND:
        case BindCode::TABLE_FULL:
            break;
        }

        return NetworkResult::TABLE_FULL;
    }

    NetworkResult FromBindingCode(BindingCode code)
    {
        switch (code)
        {
        case BindingCode::SUCCESS:
            return NetworkResult::SUCCESS;
        case BindingCode::NO_ADDRESS:
            return NetworkResult::NO_ADDRESS;
        case BindingCode::NOT_DHCP:
            return NetworkResult::NOT_DHCP;
        case BindingCode::UNBOUND:
        case BindingCode::RELEASING:
            break;
        }

        return NetworkResult::NOT_CONFIGURED;
    }

    //  Binds the interface at 'index' with 'bind', in place of its binding.  bind() checks the configuration before the
    //      interface, so the old binding goes only once the new one is known to be valid.  Under the lock.

    template <typename Bind>
    NetworkResult Rebind(uint32_t index, Bind &&bind)
    {
        {
            network_stack::bind_result bound = bind();

            if (bound)
            {
                bindings[index].emplace(minstd::move(*bound));
                return NetworkResult::SUCCESS;
            }

            if (bound.result_code() != BindCode::ALREADY_BOUND)
            {
                return FromBindCode(bound.result_code());
            }
        }

        bindings[index].reset();

        network_stack::bind_result bound = bind();

        if (!bound)
        {
            return FromBindCode(bound.result_code());
        }

        bindings[index].emplace(minstd::move(*bound));

        return NetworkResult::SUCCESS;
    }

    //  The interface's binding state, read under the lock: NO_SUCH_INTERFACE or NOT_CONFIGURED when there is none.

    template <typename Result, typename Read>
    Result ReadBound(minstd::string_view name, Read &&read)
    {
        const InterfaceIndexResult index = FindInterfaceIndex(name);

        if (!index)
        {
            return minstd::unexpected(index.result_code());
        }

        LockGuard guard(stack_lock);

        if (!bindings[*index])
        {
            return minstd::unexpected(NetworkResult::NOT_CONFIGURED);
        }

        const auto value = read(*bindings[*index]);

        if (!value)
        {
            return minstd::unexpected(FromBindingCode(value.result_code()));
        }

        return *value;
    }

    //  Configures the named interface with 'bind', then has it ring the network task.

    template <typename Bind>
    NetworkResult Configure(minstd::string_view name, Bind &&bind)
    {
        const InterfaceIndexResult index = FindInterfaceIndex(name);
        NetworkResult result = NetworkResult::SUCCESS;

        if (!index)
        {
            return index.result_code();
        }

        network_interface &nic = *GetNetworkInterface(*index);

        WithStack([&]()
                  { result = Rebind(*index, [&]()
                                    { return bind(nic); }); });

        if (result != NetworkResult::SUCCESS)
        {
            return result;
        }

        nic.set_activity_listener(listener);
        network_doorbell.Ring();

        return NetworkResult::SUCCESS;
    }
} // namespace

minimaltcpip::stack_time StackNow()
{
    return minimaltcpip::stack_time(milliseconds(NowMs()));
}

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
    return Configure(name, [&](network_interface &nic)
                     { return stack->bind(nic, configuration, StackNow()); });
}

NetworkResult StartDhcp(minstd::string_view name)
{
    return Configure(name, [](network_interface &nic)
                     { return stack->start_dhcp(nic, StackNow()); });
}

NetworkResult DeconfigureNetworkInterface(minstd::string_view name)
{
    const InterfaceIndexResult index = FindInterfaceIndex(name);

    if (!index)
    {
        return index.result_code();
    }

    //  The stack ends the release itself when polled, which the network task does at least every IDLE_WAKE.

    const uint64_t deadline_us = NowUs() + static_cast<uint64_t>(duration_cast<microseconds>(network_stack::MAX_RELEASE_WAIT + IDLE_WAKE).count());
    network_interface &nic = *GetNetworkInterface(*index);
    minstd::optional<binding> &held = bindings[*index];
    minimaltcpip::control_block_id releasing;
    NetworkResult result = NetworkResult::SUCCESS;

    WithStack([&]()
              {
                  if (!held)
                  {
                      result = NetworkResult::NOT_CONFIGURED;
                      return;
                  }

                  releasing = held->id();

                  //  RELEASING: another task's release, which this one waits for as well.

                  const binding::begin_release_result started = held->begin_release(StackNow());

                  if (!started && (started.result_code() != BindingCode::RELEASING))
                  {
                      result = FromBindingCode(started.result_code());
                  } });

    if (result != NetworkResult::SUCCESS)
    {
        return result;
    }

    network_doorbell.Ring();

    //  The network task runs ARP meanwhile, so the lock isn't held across the wait.

    for (;;)
    {
        uint32_t seen;
        uint64_t now_us;
        bool ours;
        bool done = false;

        {
            LockGuard guard(stack_lock);

            //  Another task may have finished the release, or configured the interface again since.

            ours = held && (held->id() == releasing);
            seen = stack->completions();
            now_us = NowUs();

            if (ours && (!held->address_status() || (now_us >= deadline_us)))
            {
                held.reset();
                done = true;
            }
        }

        if (!ours)
        {
            return NetworkResult::SUCCESS;
        }

        if (done)
        {
            nic.clear_activity_listener();
            return NetworkResult::SUCCESS;
        }

        waiters.Wait([&]()
                     { return stack->completions() != seen; },
                     task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }
}

ConfigurationResult GetNetworkInterfaceConfiguration(minstd::string_view name)
{
    return ReadBound<ConfigurationResult>(name, [](const binding &bound)
                                          { return bound.configuration(); });
}

DhcpStatusResult GetDhcpStatus(minstd::string_view name)
{
    return ReadBound<DhcpStatusResult>(name, [](const binding &bound)
                                       { return bound.dhcp(); });
}

AddressStatusResult GetAddressStatus(minstd::string_view name)
{
    return ReadBound<AddressStatusResult>(name, [](const binding &bound)
                                          { return bound.address_status(); });
}

NeighboursResult GetNeighbours(minstd::string_view name)
{
    return ReadBound<NeighboursResult>(name, [](const binding &bound) -> minstd::value_result<BindingCode, Neighbours>
                                       {
                                           const binding::neighbours_result cache = bound.neighbours();

                                           if (!cache)
                                           {
                                               return minstd::unexpected(cache.result_code());
                                           }

                                           Neighbours in_use;

                                           cache->for_each([&](const arp_cache::entry &entry)
                                                           { in_use.entries_[in_use.count_++] = entry; });

                                           return in_use; });
}

uint64_t GetNetworkCounter(network_stack::counter counter)
{
    return stack->count(counter);
}

PingResult Ping(ipv4_address destination, const network_stack::echo_request &request, milliseconds timeout)
{
    const uint64_t start_us = NowUs();

    //  The stack times the echo out itself, when it is polled; this deadline only covers a poll that comes late.

    const uint64_t deadline_us = start_us + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    network_stack::start_echo_result started = minstd::unexpected(network_stack::start_echo_result_code::NO_FREE_SLOT);

    WithStack([&]()
              { started = stack->start_echo(destination, request, timeout, StackNow()); });

    if (!started)
    {
        return minstd::unexpected(started.result_code());
    }

    minimaltcpip::echo &echo = *started;

    for (;;)
    {
        network_stack::echo_status status;
        uint32_t seen;
        uint64_t now_us;

        {
            LockGuard guard(stack_lock);

            status = echo.status();
            seen = stack->completions();
            now_us = NowUs();

            if ((status.state_ != network_stack::echo_state::WAITING) || (now_us >= deadline_us))
            {
                echo.close();
            }
        }

        if ((status.state_ != network_stack::echo_state::WAITING) || (now_us >= deadline_us))
        {
            return PingOutcome{.state_ = (status.state_ == network_stack::echo_state::WAITING) ? network_stack::echo_state::TIMED_OUT : status.state_,
                               .responder_ = status.responder_,
                               .error_type_ = status.error_type_,
                               .error_code_ = status.error_code_,
                               .round_trip_us_ = now_us - start_us};
        }

        waiters.Wait([&]()
                          { return stack->completions() != seen; },
                          task::WaitReason::EVENT, microseconds(deadline_us - now_us));
    }
}

ResolveResult Resolve(minstd::string_view name, milliseconds timeout)
{
    const uint64_t deadline_us = NowUs() + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    network_stack::start_lookup_result started = minstd::unexpected(network_stack::start_lookup_result_code::NO_FREE_SLOT);

    WithStack([&]()
              { started = stack->start_lookup(name, StackNow()); });

    if (!started)
    {
        return minstd::unexpected(started.result_code());
    }

    minimaltcpip::lookup &lookup = *started;

    network_doorbell.Ring();

    for (;;)
    {
        network_stack::lookup_status status;
        uint32_t seen;
        uint64_t now_us;

        {
            LockGuard guard(stack_lock);

            status = lookup.status();
            seen = stack->completions();
            now_us = NowUs();

            if ((status.state_ != network_stack::lookup_state::WAITING) || (now_us >= deadline_us))
            {
                lookup.close();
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

UdpReplyResult UdpExchange(ipv4_address destination, minimaltcpip::udp_port port, byte_view request, milliseconds timeout)
{
    const uint64_t deadline_us = NowUs() + static_cast<uint64_t>(duration_cast<microseconds>(timeout).count());
    network_stack::open_udp_result opened = minstd::unexpected(network_stack::open_udp_result_code::NO_FREE_SOCKET);
    udp_socket::send_result sent = minstd::unexpected(network_stack::send_udp_result_code::CLOSED);

    WithStack([&]()
              {
                  opened = stack->open_udp(minimaltcpip::udp_port());

                  if (opened)
                  {
                      sent = opened->send({.ip_address_ = destination, .port_ = port}, request, StackNow());
                  } });

    if (!opened)
    {
        return minstd::unexpected(UdpResultCode::NO_SOCKET);
    }

    udp_socket &socket = *opened;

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
                const udp_socket::receive_result received = socket.receive();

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
                const udp_socket::error_result error = socket.take_error();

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
              { socket.close(); });

    return result;
}

UdpBlastResult UdpBlast(ipv4_address destination, minimaltcpip::udp_port port, size_t length, milliseconds duration)
{
    UdpBlastResult result = {UdpResultCode::NO_ROUTE, 0, 0, 0};
    network_stack::open_udp_result opened = minstd::unexpected(network_stack::open_udp_result_code::NO_FREE_SOCKET);
    UdpPayload payload;

    payload.append_zeros(length);

    //  A datagram for a next hop still resolving would be held, then dropped once the few held datagrams fill.

    const PingResult resolved = Ping(destination, {.sequence_ = 0, .payload_length_ = 0}, network_stack::HOLD_TIME + milliseconds(500));
    const bool unreachable = resolved ? ((resolved->state_ == network_stack::echo_state::NO_ROUTE) || (resolved->state_ == network_stack::echo_state::UNRESOLVED) ||
                                         (resolved->state_ == network_stack::echo_state::NOT_SENT))
                                      : ((resolved.result_code() == network_stack::start_echo_result_code::NO_ROUTE) ||
                                         (resolved.result_code() == network_stack::start_echo_result_code::NOT_SENT));

    if (unreachable)
    {
        return result;
    }

    WithStack([&]()
              { opened = stack->open_udp(minimaltcpip::udp_port()); });

    if (!opened)
    {
        result.state_ = UdpResultCode::NO_SOCKET;
        return result;
    }

    udp_socket &socket = *opened;

    const uint64_t start_us = NowUs();
    const uint64_t deadline_us = start_us + static_cast<uint64_t>(duration_cast<microseconds>(duration).count());

    result.state_ = UdpResultCode::SUCCESS;

    while (NowUs() < deadline_us)
    {
        udp_socket::send_result sent;

        WithStack([&]()
                  { sent = socket.send({.ip_address_ = destination, .port_ = port}, payload.view(), StackNow()); });

        if (sent)
        {
            result.datagrams_++;
        }
        else if (sent.result_code() == network_stack::send_udp_result_code::NOT_SENT)
        {
            result.full_waits_++;
            task::Task::GetTask().SleepFor(milliseconds(1));
        }
        else
        {
            result.state_ = NotSent(sent.result_code());
            break;
        }
    }

    result.elapsed_us_ = NowUs() - start_us;

    WithStack([&]()
              { socket.close(); });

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
    case UdpResultCode::NOT_SENT:
        return "refused by the interface";
    }

    return "unknown";
}

minstd::string_view ToString(const ResolveResult &result)
{
    if (!result)
    {
        return network_stack::to_string(result.result_code());
    }

    return (result->state_ == network_stack::lookup_state::WAITING) ? "timed out" : network_stack::to_string(result->state_);
}

minstd::string_view ToString(const PingResult &result)
{
    return result ? network_stack::to_string(result->state_) : network_stack::to_string(result.result_code());
}

minstd::string_view ToString(NetworkResult result)
{
    switch (result)
    {
    case NetworkResult::SUCCESS:
        return "success";
    case NetworkResult::NO_SUCH_INTERFACE:
        return "no such interface";
    case NetworkResult::BAD_PREFIX:
        return "bad prefix";
    case NetworkResult::BAD_ADDRESS:
        return "bad address";
    case NetworkResult::BAD_GATEWAY:
        return "bad gateway";
    case NetworkResult::BAD_DNS_SERVER:
        return "bad DNS server";
    case NetworkResult::TABLE_FULL:
        return "no free binding";
    case NetworkResult::NOT_CONFIGURED:
        return "not configured";
    case NetworkResult::NO_ADDRESS:
        return "no address in use";
    case NetworkResult::NOT_DHCP:
        return "not DHCP";
    }

    return "unknown";
}
