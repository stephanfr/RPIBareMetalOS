// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/network.h"

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "devices/wifi_chip.h"
#include "heaps.h"
#include "net/ring_network_interface.h"
#include "platform/platform_info.h"
#include "platform/platform_sw_rngs.h"
#include "services/stats_db/kernel_statistic_ids.h"
#include "services/stats_db/system_stats.h"
#include "task/io_doorbell.h"
#include "task/mutex.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/wait_queue.h"

#include <array>
#include <chacha20.h>

namespace
{
    using minimaltcpip::arp_cache;
    using minimaltcpip::attached_interface;
    using minimaltcpip::byte_buffer;
    using minimaltcpip::byte_view;
    using minimaltcpip::control_block_id;
    using minimaltcpip::interface_group;
    using minimaltcpip::ip_address;
    using minimaltcpip::ipv6_settings;
    using minimaltcpip::neighbour_cache;
    using minimaltcpip::network_interface;
    using minimaltcpip::network_stack;
    using minimaltcpip::stack_key;
    using minimaltcpip::tcp_connection;
    using minimaltcpip::tcp_endpoint;
    using minimaltcpip::tcp_ending;
    using minimaltcpip::tcp_listener;
    using minimaltcpip::tcp_port;
    using minimaltcpip::tcp_progress;
    using minimaltcpip::tcp_state;
    using minimaltcpip::tcp_status;
    using minimaltcpip::udp_socket;
    using minstd::chrono::duration_cast;
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;
    using system_stats::KernelStatisticId;
    using Counter = network_stack::counter;
    using InterfaceCode = network_stack::interface_result_code;
    using ConfigureCode = network_stack::configure_result_code;
    using StartIpv6Code = network_stack::start_ipv6_result_code;

    //  The stack's platform: the scheduler's mutex, wait queues and I/O doorbell, and the physical timer.

    class KernelStackPlatform final : public minimaltcpip::stack_platform
    {
    public:
        void lock() override
        {
            mutex_.Lock();
        }

        void unlock() override
        {
            mutex_.Unlock();
        }

        void wait(uint32_t queue, const minimaltcpip::wait_condition &condition, milliseconds timeout) override
        {
            (void)queues_[queue].Wait([&]() { return condition.ready(); }, task::WaitReason::EVENT, duration_cast<microseconds>(timeout));
        }

        void wake_all(uint32_t queue) override
        {
            (void)queues_[queue].WakeAll();
        }

        void ring() override
        {
            doorbell_.Ring();
        }

        void sleep(milliseconds timeout) override
        {
            (void)doorbell_.Wait(task::WaitReason::DEVICE, duration_cast<microseconds>(timeout));
        }

        minimaltcpip::stack_time now() const override
        {
            return StackNow();
        }

    private:
        task::Mutex mutex_;
        minstd::array<task::WaitQueue, network_stack::WAIT_QUEUES> queues_;
        task::IODoorbell doorbell_;
    };

    KernelStackPlatform platform;
    minstd::unique_ptr<network_stack> stack;    //  from InitializeNetwork() on
    minstd::optional<minstd::reference_wrapper<RingNetworkInterface>> test_nic_interface;
    minstd::optional<minstd::reference_wrapper<RingNetworkInterface>> wifi_interface;

    //  Each configured interface's attachment, at its index in the interface registry.  The stack reads an interface
    //      only while it is attached, so an unconfigured one's frames are a test's to take.  Under attachments_lock,
    //      which is never held across a wait.

    minstd::array<minstd::optional<attached_interface>, minimaltcpip::network_stack_limits::MAX_NETWORK_INTERFACES> attachments;
    task::Mutex attachments_lock;

    uint64_t NowMs()
    {
        return static_cast<uint64_t>(duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count());
    }

    uint64_t NowUs()
    {
        return static_cast<uint64_t>(duration_cast<microseconds>(PhysicalTimer::Now().time_since_epoch()).count());
    }

    int64_t Dropped()
    {
        return static_cast<int64_t>(stack->count(Counter::IP_MALFORMED) + stack->count(Counter::IP_FRAGMENTS_DROPPED) +
                                    stack->count(Counter::IP_NOT_FOR_US) + stack->count(Counter::IP_UNKNOWN_PROTOCOLS));
    }

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_RECEIVED>
        ip_received("net", "ip_received", "IP datagrams received by the stack",
                    []() { return static_cast<int64_t>(stack->count(Counter::IP_RECEIVED)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_SENT>
        ip_sent("net", "ip_sent", "IP datagrams the stack handed to an interface",
                []() { return static_cast<int64_t>(stack->count(Counter::IP_SENT)); });

    system_stats::KernelProbeStatistic<KernelStatisticId::NET_IP_DROPPED>
        ip_dropped("net", "ip_dropped", "IP datagrams dropped: malformed, fragments, not for us, or an unknown protocol", Dropped);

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
                stack->run_once();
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
        case network_stack::send_udp_result_code::AMBIGUOUS_LINK:
            return UdpResultCode::AMBIGUOUS_LINK;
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

    NetworkResult FromConfigureCode(ConfigureCode code)
    {
        switch (code)
        {
        case ConfigureCode::SUCCESS:
            return NetworkResult::SUCCESS;
        case ConfigureCode::BAD_PREFIX:
            return NetworkResult::BAD_PREFIX;
        case ConfigureCode::BAD_ADDRESS:
            return NetworkResult::BAD_ADDRESS;
        case ConfigureCode::BAD_GATEWAY:
            return NetworkResult::BAD_GATEWAY;
        case ConfigureCode::BAD_DNS_SERVER:
            return NetworkResult::BAD_DNS_SERVER;
        case ConfigureCode::DETACHED:
        case ConfigureCode::RELEASING:
            break;
        }

        return NetworkResult::NOT_CONFIGURED;
    }

    NetworkResult FromInterfaceCode(InterfaceCode code)
    {
        switch (code)
        {
        case InterfaceCode::SUCCESS:
            return NetworkResult::SUCCESS;
        case InterfaceCode::NO_ADDRESS:
            return NetworkResult::NO_ADDRESS;
        case InterfaceCode::NOT_DHCP:
            return NetworkResult::NOT_DHCP;
        case InterfaceCode::DETACHED:
        case InterfaceCode::RELEASING:
            break;
        }

        return NetworkResult::NOT_CONFIGURED;
    }

    NetworkResult FromStartIpv6Code(StartIpv6Code code)
    {
        switch (code)
        {
        case StartIpv6Code::SUCCESS:
            return NetworkResult::SUCCESS;
        case StartIpv6Code::BAD_PREFIX:
            return NetworkResult::BAD_PREFIX;
        case StartIpv6Code::BAD_ADDRESS:
            return NetworkResult::BAD_ADDRESS;
        case StartIpv6Code::BAD_GATEWAY:
            return NetworkResult::BAD_GATEWAY;
        case StartIpv6Code::BAD_DNS_SERVER:
            return NetworkResult::BAD_DNS_SERVER;
        case StartIpv6Code::MTU_TOO_SMALL:
            return NetworkResult::MTU_TOO_SMALL;
        case StartIpv6Code::DETACHED:
            break;
        }

        return NetworkResult::NOT_CONFIGURED;
    }

    //  IPv6 is started whether IPv4 is releasing or not.

    bool Releasing(const minstd::status_result<StartIpv6Code> &)
    {
        return false;
    }

    NetworkResult FromResult(const minstd::status_result<StartIpv6Code> &result)
    {
        return result ? NetworkResult::SUCCESS : FromStartIpv6Code(result.result_code());
    }

    bool Releasing(const minstd::status_result<ConfigureCode> &result)
    {
        return !result && (result.result_code() == ConfigureCode::RELEASING);
    }

    bool Releasing(const minstd::status_result<InterfaceCode> &result)
    {
        return !result && (result.result_code() == InterfaceCode::RELEASING);
    }

    NetworkResult FromResult(const minstd::status_result<ConfigureCode> &result)
    {
        return result ? NetworkResult::SUCCESS : FromConfigureCode(result.result_code());
    }

    NetworkResult FromResult(const minstd::status_result<InterfaceCode> &result)
    {
        return result ? NetworkResult::SUCCESS : FromInterfaceCode(result.result_code());
    }

    //  The interface's attachment state: NO_SUCH_INTERFACE or NOT_CONFIGURED when there is none.

    template <typename Result, typename Read>
    Result ReadAttached(minstd::string_view name, Read &&read)
    {
        const InterfaceIndexResult index = FindInterfaceIndex(name);

        if (!index)
        {
            return minstd::unexpected(index.result_code());
        }

        LockGuard locked(attachments_lock);

        if (!attachments[*index])
        {
            return minstd::unexpected(NetworkResult::NOT_CONFIGURED);
        }

        const auto value = read(*attachments[*index]);

        if (!value)
        {
            return minstd::unexpected(FromInterfaceCode(value.result_code()));
        }

        return *value;
    }

    //  Attaches the named interface if it isn't, and gives it its address with 'apply'.  An attachment releasing its
    //      lease is replaced by a new one, which the releasing task then leaves alone.  A configuration refused leaves
    //      the old one in place, or the interface detached if it had none.

    template <typename Apply>
    NetworkResult Configure(minstd::string_view name, Apply &&apply)
    {
        const InterfaceIndexResult index = FindInterfaceIndex(name);

        if (!index)
        {
            return index.result_code();
        }

        network_interface &nic = *GetNetworkInterface(*index);
        LockGuard locked(attachments_lock);
        minstd::optional<attached_interface> &held = attachments[*index];
        const bool new_attachment = !held;

        for (uint32_t attempt = 0; attempt < 2; attempt++)
        {
            if (!held)
            {
                //  The registry holds no more interfaces than the stack attaches, and only this attaches them.

                network_stack::attach_result attached = stack->attach(nic);

                if (!attached)
                {
                    return NetworkResult::TABLE_FULL;
                }

                held.emplace(minstd::move(*attached));
            }

            const auto applied = apply(*held);

            if (!Releasing(applied))
            {
                if (!applied && new_attachment)
                {
                    held.reset();
                }

                return FromResult(applied);
            }

            held.reset();
        }

        return NetworkResult::NOT_CONFIGURED;
    }

    using GroupResult = minstd::value_result<NetworkResult, interface_group>;

    //  Every interface for no zone, else the one it names if it is configured.

    GroupResult Interfaces(minstd::string_view zone)
    {
        if (zone.empty())
        {
            return stack->interfaces();
        }

        const InterfaceIndexResult index = FindInterfaceIndex(zone);

        if (!index)
        {
            return minstd::unexpected(index.result_code());
        }

        LockGuard locked(attachments_lock);

        if (!attachments[*index])
        {
            return minstd::unexpected(NetworkResult::NOT_CONFIGURED);
        }

        const network_stack::group_result group = stack->group({*attachments[*index]});

        if (!group)
        {
            return minstd::unexpected(NetworkResult::NOT_CONFIGURED);
        }

        return *group;
    }

    //  The interface's MAC hashed with the board's serial number as the key: as hidden as the serial number, which
    //      nothing sends.

    stack_key::bytes_type IdentifierSecret(const network_interface &nic)
    {
        const uint64_t serial = GetPlatformInfo().GetBoardSerialNumber();
        const minimaltcpip::mac_address mac = nic.address();
        const minimalcrypto::byte_view address(mac.bytes());
        minimalcrypto::chacha20_key::array_type key = {};
        minimalcrypto::chacha20_nonce::array_type nonce = {};
        stack_key::bytes_type secret = {};

        for (size_t i = 0; i < sizeof(serial); i++)
        {
            key[i] = static_cast<uint8_t>(serial >> (8 * i));
        }

        //  The address fills the block counter, then the nonce.

        minimalcrypto::byte_region(nonce).put(address.subview(sizeof(uint32_t)));

        minimalcrypto::chacha20(minimalcrypto::chacha20_key(key), minimalcrypto::chacha20_nonce(nonce), address.le32(0))
            .apply(minimalcrypto::byte_region(secret));

        return secret;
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

    network_stack::create_result created = network_stack::create(__os_static_heap_resource, *key, platform, GetPlatformInfo().GetTcpBufferSizes());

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
    return Configure(name, [&](attached_interface &attached)
                     { return attached.configure(configuration); });
}

NetworkResult StartDhcp(minstd::string_view name)
{
    return Configure(name, [](attached_interface &attached)
                     { return attached.start_dhcp(); });
}

NetworkResult DeconfigureNetworkInterface(minstd::string_view name)
{
    const InterfaceIndexResult index = FindInterfaceIndex(name);

    if (!index)
    {
        return index.result_code();
    }

    //  The stack ends the release itself, which the network task gets to at least every IDLE_WAKE.

    const minimaltcpip::stack_time deadline = StackNow() + network_stack::MAX_RELEASE_WAIT + network_stack::IDLE_WAKE;
    minstd::optional<attached_interface> &held = attachments[*index];
    control_block_id releasing;

    {
        LockGuard locked(attachments_lock);

        if (!held)
        {
            return NetworkResult::NOT_CONFIGURED;
        }

        releasing = held->id();

        //  RELEASING: another task's release, which this one waits for as well.

        const attached_interface::begin_release_result started = held->begin_release();

        if (!started && (started.result_code() != InterfaceCode::RELEASING))
        {
            return FromInterfaceCode(started.result_code());
        }
    }

    //  The network task runs ARP meanwhile.  Another task may finish the release, or configure the interface again,
    //      so this watches the attachment by id, without the lock or 'held': a release ends with no address.

    (void)stack->wait_any(deadline, [&]()
                          {
                              const network_stack::interface_progress progress = stack->interface_progress_of(releasing);

                              return !progress.attached_ || (progress.address_ == network_stack::address_state::NONE); });

    LockGuard locked(attachments_lock);

    if (held && (held->id() == releasing))
    {
        held.reset();
    }

    return NetworkResult::SUCCESS;
}

ConfigurationResult GetNetworkInterfaceConfiguration(minstd::string_view name)
{
    return ReadAttached<ConfigurationResult>(name, [](const attached_interface &bound)
                                          { return bound.configuration(); });
}

DhcpStatusResult GetDhcpStatus(minstd::string_view name)
{
    return ReadAttached<DhcpStatusResult>(name, [](const attached_interface &bound)
                                       { return bound.dhcp(); });
}

AddressStatusResult GetAddressStatus(minstd::string_view name)
{
    return ReadAttached<AddressStatusResult>(name, [](const attached_interface &bound)
                                          { return bound.address_status(); });
}

NeighboursResult GetNeighbours(minstd::string_view name)
{
    return ReadAttached<NeighboursResult>(name, [](const attached_interface &bound) -> minstd::value_result<InterfaceCode, Neighbours>
                                       {
                                           const attached_interface::neighbours_result cache = bound.neighbours();

                                           if (!cache)
                                           {
                                               return minstd::unexpected(cache.result_code());
                                           }

                                           Neighbours in_use;

                                           cache->for_each([&](const arp_cache::entry &entry)
                                                           { in_use.entries_[in_use.count_++] = entry; });

                                           return in_use; });
}

NetworkResult StartIpv6(minstd::string_view name, const ipv6_settings &settings)
{
    const NetworkInterfaceResult nic = FindNetworkInterface(name);

    if (!nic)
    {
        return nic.result_code();
    }

    ipv6_settings with_secret = settings;

    if (!with_secret.identifier_secret_)
    {
        with_secret.identifier_secret_ = IdentifierSecret(*nic);
    }

    return Configure(name, [&](attached_interface &attached)
                     { return attached.start_ipv6(with_secret); });
}

NetworkResult StopIpv6(minstd::string_view name)
{
    const InterfaceIndexResult index = FindInterfaceIndex(name);

    if (!index)
    {
        return index.result_code();
    }

    LockGuard locked(attachments_lock);

    if (!attachments[*index])
    {
        return NetworkResult::NOT_CONFIGURED;
    }

    return FromResult(attachments[*index]->stop_ipv6());
}

Ipv6StatusResult GetIpv6Status(minstd::string_view name)
{
    return ReadAttached<Ipv6StatusResult>(name, [](const attached_interface &bound)
                                          { return bound.ipv6(); });
}

Ipv6NeighboursResult GetIpv6Neighbours(minstd::string_view name)
{
    return ReadAttached<Ipv6NeighboursResult>(name, [](const attached_interface &bound) -> minstd::value_result<InterfaceCode, Ipv6Neighbours>
                                              {
                                                  const attached_interface::ipv6_neighbours_result cache = bound.ipv6_neighbours();

                                                  if (!cache)
                                                  {
                                                      return minstd::unexpected(cache.result_code());
                                                  }

                                                  Ipv6Neighbours in_use;

                                                  cache->for_each([&](const neighbour_cache::entry &entry)
                                                                  { in_use.entries_[in_use.count_++] = entry; });

                                                  return in_use; });
}

uint64_t GetNetworkCounter(network_stack::counter counter)
{
    return stack->count(counter);
}

PingResult Ping(const ip_address &destination, const network_stack::echo_request &request, milliseconds timeout, minstd::string_view zone)
{
    const uint64_t start_us = NowUs();
    const GroupResult group = Interfaces(zone);

    if (!group)
    {
        return minstd::unexpected(network_stack::start_echo_result_code::NO_ROUTE);
    }

    //  The stack times the echo out itself, when it is polled; this deadline only covers a poll that comes late.

    const minimaltcpip::stack_time deadline = StackNow() + timeout;
    network_stack::start_echo_result started = group->start_echo(destination, request, timeout);

    if (!started)
    {
        return minstd::unexpected(started.result_code());
    }

    minimaltcpip::echo &echo = *started;

    (void)echo.wait_until(deadline, [&]()
                          { return echo.state() != network_stack::echo_state::WAITING; });

    const uint64_t end_us = NowUs();
    const network_stack::echo_status status = echo.status();

    echo.close();

    return PingOutcome{.state_ = (status.state_ == network_stack::echo_state::WAITING) ? network_stack::echo_state::TIMED_OUT : status.state_,
                       .responder_ = status.responder_,
                       .error_type_ = status.error_type_,
                       .error_code_ = status.error_code_,
                       .round_trip_us_ = end_us - start_us};
}

ResolveResult Resolve(minstd::string_view name, milliseconds timeout)
{
    const minimaltcpip::stack_time deadline = StackNow() + timeout;
    network_stack::start_lookup_result started = stack->interfaces().start_lookup(name);

    if (!started)
    {
        return minstd::unexpected(started.result_code());
    }

    minimaltcpip::lookup &lookup = *started;

    (void)lookup.wait_until(deadline, [&]()
                            { return lookup.state() != network_stack::lookup_state::WAITING; });

    const network_stack::lookup_status status = lookup.status();

    lookup.close();

    return status;
}

UdpReplyResult UdpExchange(const ip_address &destination, minimaltcpip::udp_port port, byte_view request, milliseconds timeout, minstd::string_view zone)
{
    const minimaltcpip::stack_time deadline = StackNow() + timeout;
    const GroupResult group = Interfaces(zone);

    if (!group)
    {
        return minstd::unexpected(UdpResultCode::NO_ROUTE);
    }

    network_stack::open_udp_result opened = group->open_udp(minimaltcpip::udp_port());

    if (!opened)
    {
        return minstd::unexpected(UdpResultCode::NO_SOCKET);
    }

    udp_socket &socket = *opened;
    const udp_socket::send_result sent = socket.send({.ip_address_ = destination, .port_ = port}, request);
    UdpReplyResult result = minstd::unexpected(sent ? UdpResultCode::TIMED_OUT : NotSent(sent.result_code()));

    //  Datagrams from anywhere else are read and dropped.  Receiving and the error take no lock.

    if (sent)
    {
        (void)socket.wait_until(deadline, [&]()
                              {
                                  for (udp_socket::receive_result received = socket.receive(); received; received = socket.receive())
                                  {
                                      if ((received->source_.ip_address_ == destination) && (received->source_.port_ == port))
                                      {
                                          result = received->payload_;
                                          return true;
                                      }
                                  }

                                  const udp_socket::error_result error = socket.take_error();

                                  if (error && (error->destination_.ip_address_ == destination) && (error->destination_.port_ == port))
                                  {
                                      result = minstd::unexpected(UdpResultCode::UNREACHABLE);
                                      return true;
                                  }

                                  return false; });
    }

    socket.close();

    return result;
}

UdpBlastResult UdpBlast(const ip_address &destination, minimaltcpip::udp_port port, size_t length, milliseconds duration, minstd::string_view zone)
{
    UdpBlastResult result = {UdpResultCode::NO_ROUTE, 0, 0, 0};
    UdpPayload payload;

    payload.append_zeros(length);

    //  A datagram for a next hop still resolving would be held, then dropped once the few held datagrams fill.

    const PingResult resolved = Ping(destination, {.sequence_ = 0, .payload_length_ = 0}, network_stack::HOLD_TIME + milliseconds(500), zone);
    const bool unreachable = resolved ? ((resolved->state_ == network_stack::echo_state::UNRESOLVED) || (resolved->state_ == network_stack::echo_state::NOT_SENT))
                                      : ((resolved.result_code() == network_stack::start_echo_result_code::NO_ROUTE) ||
                                         (resolved.result_code() == network_stack::start_echo_result_code::NOT_SENT));

    const GroupResult group = Interfaces(zone);

    if (unreachable || !group)
    {
        return result;
    }

    if (!resolved && (resolved.result_code() == network_stack::start_echo_result_code::AMBIGUOUS_LINK))
    {
        result.state_ = UdpResultCode::AMBIGUOUS_LINK;
        return result;
    }

    network_stack::open_udp_result opened = group->open_udp(minimaltcpip::udp_port());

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
        const udp_socket::send_result sent = socket.send({.ip_address_ = destination, .port_ = port}, payload.view());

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

    socket.close();

    return result;
}

namespace
{
    using TcpCode = minimaltcpip::tcp_connection_result_code;

    constexpr milliseconds BLAST_CONNECT_TIMEOUT(10000);    //  the next hop resolved first, if it must be
    constexpr milliseconds BLAST_CLOSE_TIMEOUT(30000);

    const minstd::array<uint8_t, 4096> BLAST_BYTES = {};

    minimaltcpip::stack_time Deadline(milliseconds timeout)
    {
        return StackNow() + timeout;
    }

    milliseconds Remaining(minimaltcpip::stack_time deadline)
    {
        const minimaltcpip::stack_time now = StackNow();

        return (deadline > now) ? milliseconds(deadline - now) : milliseconds(0);
    }

    //  How a connection that has ended did.

    TcpResultCode Ended(tcp_ending ending)
    {
        switch (ending)
        {
        case tcp_ending::CLOSED:
            return TcpResultCode::ENDED;
        case tcp_ending::REFUSED:
            return TcpResultCode::REFUSED;
        case tcp_ending::RESET:
            return TcpResultCode::RESET;
        case tcp_ending::TIMED_OUT:
            return TcpResultCode::GAVE_UP;
        case tcp_ending::ADDRESS_LOST:
            return TcpResultCode::ADDRESS_LOST;
        case tcp_ending::UNREACHABLE:
            return TcpResultCode::UNREACHABLE;
        case tcp_ending::OPEN:
        case tcp_ending::ABORTED:
            break;
        }

        return TcpResultCode::CLOSED;
    }

    bool Connecting(tcp_state state)
    {
        return (state == tcp_state::SYN_SENT) || (state == tcp_state::SYN_RECEIVED);
    }

    bool Finished(tcp_state state)
    {
        return (state == tcp_state::CLOSED) || (state == tcp_state::TIME_WAIT);
    }

    TcpResultCode FromConnectCode(network_stack::connect_tcp_result_code code)
    {
        switch (code)
        {
        case network_stack::connect_tcp_result_code::BAD_PORT:
            return TcpResultCode::BAD_PORT;
        case network_stack::connect_tcp_result_code::BAD_DESTINATION:
            return TcpResultCode::BAD_DESTINATION;
        case network_stack::connect_tcp_result_code::NO_FREE_CONNECTION:
            return TcpResultCode::NO_CONNECTION;
        case network_stack::connect_tcp_result_code::AMBIGUOUS_LINK:
            return TcpResultCode::AMBIGUOUS_LINK;
        default:
            return TcpResultCode::NO_ROUTE;
        }
    }

    TcpResultCode FromListenCode(network_stack::listen_tcp_result_code code)
    {
        switch (code)
        {
        case network_stack::listen_tcp_result_code::BAD_PORT:
            return TcpResultCode::BAD_PORT;
        case network_stack::listen_tcp_result_code::PORT_IN_USE:
            return TcpResultCode::PORT_IN_USE;
        default:
            return TcpResultCode::NO_CONNECTION;
        }
    }
} // namespace

TcpStream::ConnectResult TcpStream::Connect(const tcp_endpoint &remote, milliseconds timeout, minstd::string_view zone)
{
    const minimaltcpip::stack_time deadline = Deadline(timeout);
    const GroupResult group = Interfaces(zone);

    if (!group)
    {
        return minstd::unexpected(TcpResultCode::NO_ROUTE);
    }

    network_stack::connect_tcp_result started = group->connect_tcp(remote, {});

    if (!started)
    {
        return minstd::unexpected(FromConnectCode(started.result_code()));
    }

    TcpStream stream(minstd::move(*started));
    tcp_progress progress;

    (void)stream.connection_.wait_until(deadline, [&]()
          {
              progress = stream.connection_.progress();
              return !Connecting(progress.state_); });

    const TcpResultCode code = Connecting(progress.state_)               ? TcpResultCode::TIMED_OUT
                               : (progress.state_ == tcp_state::CLOSED) ? Ended(progress.ending_)
                                                                        : TcpResultCode::SUCCESS;

    if (code != TcpResultCode::SUCCESS)
    {
        return minstd::unexpected(code);
    }

    return minstd::move(stream);
}

TcpStream::ConnectResult TcpStream::Connect(minstd::string_view name, tcp_port port, milliseconds timeout)
{
    const minimaltcpip::stack_time deadline = Deadline(timeout);
    const ResolveResult resolved = Resolve(name, timeout);

    if (!resolved || resolved->addresses_.empty())
    {
        return minstd::unexpected(TcpResultCode::NOT_RESOLVED);
    }

    const size_t last = resolved->addresses_.size() - 1;

    for (size_t i = 0; i < last; i++)
    {
        ConnectResult connected = Connect({.ip_address_ = resolved->addresses_[i], .port_ = port}, Remaining(deadline) / (last + 1 - i));

        if (connected)
        {
            return connected;
        }
    }

    return Connect({.ip_address_ = resolved->addresses_[last], .port_ = port}, Remaining(deadline));
}

TcpStream::~TcpStream()
{
    connection_.close();
}

TcpStream::SendResult TcpStream::Send(byte_view data, milliseconds timeout)
{
    size_t queued = 0;
    TcpResultCode stopped = TcpResultCode::TIMED_OUT;

    //  Without the lock: the network task sends what is written.

    (void)connection_.wait_until(Deadline(timeout), [&]()
          {
              while (queued < data.length())
              {
                  const tcp_connection::send_result taken = connection_.send(data.subview(queued));

                  if (!taken)
                  {
                      if (taken.result_code() == TcpCode::FULL)
                      {
                          return false;
                      }

                      stopped = (taken.result_code() == TcpCode::CLOSING) ? TcpResultCode::CLOSED : Ended(connection_.progress().ending_);
                      return true;
                  }

                  queued += *taken;
              }

              return true; });

    if ((queued == 0) && (data.length() > 0))
    {
        return minstd::unexpected(stopped);
    }

    return queued;
}

TcpStream::ReceiveResult TcpStream::Receive(milliseconds timeout)
{
    ReceiveResult result = minstd::unexpected(TcpResultCode::TIMED_OUT);

    (void)connection_.wait_until(Deadline(timeout), [&]()
          {
              const tcp_connection::receive_result read = connection_.receive();

              if (read)
              {
                  result = *read;
                  return true;
              }

              if (read.result_code() == TcpCode::EMPTY)
              {
                  return false;
              }

              result = minstd::unexpected((read.result_code() == TcpCode::END) ? TcpResultCode::ENDED : Ended(connection_.progress().ending_));
              return true; });

    return result;
}

TcpResultCode TcpStream::Shutdown()
{
    const tcp_connection::shutdown_result shut = connection_.shutdown();

    if (!shut && (shut.result_code() != TcpCode::CLOSING))
    {
        return Ended(connection_.status().ending_);
    }

    return TcpResultCode::SUCCESS;
}

TcpResultCode TcpStream::AwaitClose(milliseconds timeout)
{
    tcp_progress progress;

    (void)connection_.wait_until(Deadline(timeout), [&]()
          {
              progress = connection_.progress();
              return Finished(progress.state_); });

    if (!Finished(progress.state_))
    {
        return TcpResultCode::TIMED_OUT;
    }

    return (progress.ending_ == tcp_ending::CLOSED) ? TcpResultCode::SUCCESS : Ended(progress.ending_);
}

void TcpStream::Abort()
{
    connection_.abort();
}

tcp_status TcpStream::Status() const
{
    return connection_.status();
}

namespace
{
    //  Sends on a stream 'connect' makes, finishes, and reads until the peer finishes too.

    template <typename Connect>
    TcpReplyResult Exchange(Connect &&connect, byte_view request, milliseconds timeout, minstd::pmr::memory_resource &resource)
    {
        void *const memory = resource.allocate(sizeof(TcpReply), alignof(TcpReply));

        if (memory == nullptr)
        {
            return minstd::unexpected(TcpResultCode::NO_MEMORY);
        }

        minstd::unique_ptr<TcpReply> reply(new (memory) TcpReply(), resource);

        const minimaltcpip::stack_time deadline = Deadline(timeout);
        TcpStream::ConnectResult stream = connect(timeout);

        if (!stream)
        {
            return minstd::unexpected(stream.result_code());
        }

        const TcpStream::SendResult sent = stream->Send(request, Remaining(deadline));

        if (!sent)
        {
            return minstd::unexpected(sent.result_code());
        }

        if (*sent < request.length())
        {
            return minstd::unexpected(TcpResultCode::TIMED_OUT);
        }

        const TcpResultCode shut = stream->Shutdown();

        if (shut != TcpResultCode::SUCCESS)
        {
            return minstd::unexpected(shut);
        }

        for (;;)
        {
            const TcpStream::ReceiveResult received = stream->Receive(Remaining(deadline));

            if (!received)
            {
                if (received.result_code() != TcpResultCode::ENDED)
                {
                    return minstd::unexpected(received.result_code());
                }

                break;
            }

            reply->append(*received);
        }

        const TcpResultCode closed = stream->AwaitClose(Remaining(deadline));

        if (closed != TcpResultCode::SUCCESS)
        {
            return minstd::unexpected(closed);
        }

        return minstd::move(reply);
    }
} // namespace

TcpReplyResult TcpExchange(const tcp_endpoint &remote, byte_view request, milliseconds timeout, minstd::pmr::memory_resource &resource, minstd::string_view zone)
{
    return Exchange([&](milliseconds within)
                    { return TcpStream::Connect(remote, within, zone); }, request, timeout, resource);
}

TcpReplyResult TcpExchange(minstd::string_view name, tcp_port port, byte_view request, milliseconds timeout, minstd::pmr::memory_resource &resource)
{
    return Exchange([&](milliseconds within)
                    { return TcpStream::Connect(name, port, within); }, request, timeout, resource);
}

TcpTransferResult TcpBlast(const tcp_endpoint &remote, milliseconds duration, minstd::string_view zone)
{
    TcpTransferResult result = {TcpResultCode::SUCCESS, 0, 0, 0};
    TcpStream::ConnectResult stream = TcpStream::Connect(remote, BLAST_CONNECT_TIMEOUT, zone);

    if (!stream)
    {
        result.state_ = stream.result_code();
        return result;
    }

    result.connections_ = 1;

    const uint64_t start_us = NowUs();
    const minimaltcpip::stack_time deadline = Deadline(duration);

    while (StackNow() < deadline)
    {
        const TcpStream::SendResult sent = stream->Send(byte_view(BLAST_BYTES), Remaining(deadline));

        if (!sent)
        {
            result.state_ = (sent.result_code() == TcpResultCode::TIMED_OUT) ? TcpResultCode::SUCCESS : sent.result_code();
            break;
        }

        result.bytes_ += *sent;
    }

    if (result.state_ == TcpResultCode::SUCCESS)
    {
        result.state_ = stream->Shutdown();
    }

    if (result.state_ == TcpResultCode::SUCCESS)
    {
        result.state_ = stream->AwaitClose(BLAST_CLOSE_TIMEOUT);
    }

    result.elapsed_us_ = NowUs() - start_us;

    return result;
}

TcpTransferResult TcpSink(tcp_port port, milliseconds duration)
{
    TcpTransferResult result = {TcpResultCode::SUCCESS, 0, 0, 0};
    network_stack::listen_tcp_result listening = stack->interfaces().listen_tcp(port, {});

    if (!listening)
    {
        result.state_ = FromListenCode(listening.result_code());
        return result;
    }

    minstd::array<minstd::optional<tcp_connection>, MAX_SINK_CONNECTIONS> connections;
    const uint64_t start_us = NowUs();

    //  Each connection is read until its peer finishes, then finished from this end, and let go once it has closed.  A
    //      slot let go takes the next connection waiting at once: what accept() completes here wakes nobody.

    (void)stack->wait_any(Deadline(duration), [&]()
          {
              for (minstd::optional<tcp_connection> &connection : connections)
              {
                  for (;;)
                  {
                      if (!connection)
                      {
                          tcp_listener::accept_result accepted = listening->accept();

                          if (!accepted)
                          {
                              break;
                          }

                          connection.emplace(minstd::move(*accepted));
                          result.connections_++;
                      }

                      tcp_connection::receive_result read = connection->receive();

                      for (; read; read = connection->receive())
                      {
                          result.bytes_ += read->length();
                      }

                      if (read.result_code() == TcpCode::END)
                      {
                          (void)connection->shutdown();
                      }

                      if (!Finished(connection->progress().state_))
                      {
                          break;
                      }

                      connection.reset();
                  }
              }

              return false; });

    for (minstd::optional<tcp_connection> &connection : connections)
    {
        connection.reset();
    }

    listening->close();

    result.elapsed_us_ = NowUs() - start_us;

    return result;
}

minstd::string_view ToString(TcpResultCode result)
{
    switch (result)
    {
    case TcpResultCode::SUCCESS:
        return "success";
    case TcpResultCode::TIMED_OUT:
        return "timed out";
    case TcpResultCode::BAD_PORT:
        return "bad port";
    case TcpResultCode::BAD_DESTINATION:
        return "not a host's address";
    case TcpResultCode::NO_ROUTE:
        return "no route";
    case TcpResultCode::NO_CONNECTION:
        return "no connection free";
    case TcpResultCode::PORT_IN_USE:
        return "port in use";
    case TcpResultCode::ENDED:
        return "ended by the peer";
    case TcpResultCode::REFUSED:
        return "refused";
    case TcpResultCode::RESET:
        return "reset";
    case TcpResultCode::UNREACHABLE:
        return "unreachable";
    case TcpResultCode::GAVE_UP:
        return "gave up, nothing acknowledged";
    case TcpResultCode::ADDRESS_LOST:
        return "its address went out of use";
    case TcpResultCode::CLOSED:
        return "closed";
    case TcpResultCode::NO_MEMORY:
        return "no memory";
    case TcpResultCode::AMBIGUOUS_LINK:
        return "link-local: name the interface, ADDRESS%INTERFACE";
    case TcpResultCode::NOT_RESOLVED:
        return "no address for the name";
    }

    return "unknown";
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
    case UdpResultCode::AMBIGUOUS_LINK:
        return "link-local: name the interface, ADDRESS%INTERFACE";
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
    case NetworkResult::MTU_TOO_SMALL:
        return "MTU below IPv6's 1280";
    }

    return "unknown";
}
