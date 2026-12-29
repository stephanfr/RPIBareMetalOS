// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/network.h"

#include <string.h>

#include <algorithm>
#include <array>

#include <chacha20.h>

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "devices/wifi_chip.h"
#include "heaps.h"
#include "net/address_conversion.h"
#include "net/network_client.h"
#include "platform/platform_info.h"
#include "task/channels.h"
#include "task/mutex.h"
#include "task/runnable.h"
#include "task/task_impl.h"

namespace
{
    using minimaltcpip::ip_address;
    using minimaltcpip::ipv6_settings;
    using minimaltcpip::network_stack;
    using minimaltcpip::tcp_endpoint;
    using minimaltcpip::tcp_port;
    using minstd::byte_region;
    using minstd::byte_view;
    using minstd::chrono::duration_cast;
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;

    //  Beyond the time the service gives it: the answer has to come back too.

    constexpr milliseconds ANSWER_TIME(1000);

    constexpr milliseconds RESOLUTION_TIME = network_stack::HOLD_TIME + milliseconds(500);
    constexpr milliseconds BLAST_CONNECT_TIMEOUT(10000);    //  the next hop resolved first, if it must be
    constexpr milliseconds BLAST_CLOSE_TIMEOUT(30000);

    //  What an interface was told to do, as the service was told it.

    struct Settings
    {
        minstd::optional<NetworkConfiguration> ipv4_;
        minstd::optional<NetworkConfiguration> ipv6_;
    };

    struct Interface
    {
        minstd::string_view name_;
        uint32_t number_;               //  the service's
        Settings settings_;
    };

    //  In the order of the service's NETWORK_ARGUMENT_* bits.

    Interface interfaces[] = {
        {.name_ = TEST_NIC_INTERFACE_NAME, .number_ = 1, .settings_ = {}},
        {.name_ = WIFI_INTERFACE_NAME, .number_ = 2, .settings_ = {}},
    };

    uint32_t interface_count = 1;

    //  Held across the calls that configure, so that a new service is told of one thing at a time.

    task::Mutex settings_lock;
    uint32_t service_told = 0;          //  the process that has the settings

    uint64_t NowUs()
    {
        return static_cast<uint64_t>(duration_cast<microseconds>(PhysicalTimer::Now().time_since_epoch()).count());
    }

    milliseconds Remaining(int64_t deadline)
    {
        return milliseconds(minstd::max(deadline - NetworkNow(), static_cast<int64_t>(0)));
    }

    int64_t Deadline(milliseconds timeout)
    {
        return NetworkNow() + timeout.count();
    }

    NetworkResult ResultOf(const NetworkAnswer &answer)
    {
        if (answer.channel_ != CHANNEL_SUCCESS)
        {
            return NetworkResult::NO_SERVICE;
        }

        const bool known = (answer.reply_.result <= NETWORK_SUCCESS) && (answer.reply_.result >= NETWORK_MTU_TOO_SMALL);

        return known ? static_cast<NetworkResult>(answer.reply_.result) : NetworkResult::BAD_REQUEST;
    }

    using InterfaceResult = minstd::reference_result<NetworkResult, Interface>;

    InterfaceResult FindInterface(minstd::string_view name)
    {
        for (uint32_t i = 0; i < interface_count; i++)
        {
            if (interfaces[i].name_ == name)
            {
                return interfaces[i];
            }
        }

        return minstd::unexpected(NetworkResult::NO_SUCH_INTERFACE);
    }

    //  The number of the interface to leave by: 0, for no zone, lets the service choose.

    NetworkValue<uint32_t> NumberOf(minstd::string_view zone)
    {
        if (zone.empty())
        {
            return 0U;
        }

        const InterfaceResult interface = FindInterface(zone);

        if (!interface)
        {
            return minstd::unexpected(NetworkResult::NO_ROUTE);
        }

        return interface->number_;
    }

    template <typename Report>
    byte_view BytesOf(const Report &report)
    {
        return byte_view(reinterpret_cast<const uint8_t *>(&report), sizeof(report));
    }

    //  Up to MOST of the reports that 'operation' gives of an interface, or of the stack for interface 0.

    template <typename Report, size_t MOST>
    NetworkValue<minstd::inplace_vector<Report, MOST>> Ask(uint32_t operation, uint32_t interface)
    {
        auto bytes = dynamic_new<minstd::array<uint8_t, MOST * sizeof(Report)>>();

        if (!bytes)
        {
            return minstd::unexpected(NetworkResult::NO_MEMORY);
        }

        const NetworkAnswer answer = AskNetwork({.operation = operation, .interface = interface}, {}, byte_region(*bytes));

        if (!answer.Gave(NETWORK_SUCCESS))
        {
            return minstd::unexpected(ResultOf(answer));
        }

        minstd::inplace_vector<Report, MOST> reports;

        for (size_t i = 0; (i + 1) * sizeof(Report) <= answer.reply_.length; i++)
        {
            Report report;

            memcpy(&report, bytes->data() + i * sizeof(report), sizeof(report));
            reports.push_back(report);
        }

        return reports;
    }

    template <typename Report>
    NetworkValue<Report> AskOf(uint32_t operation, minstd::string_view name)
    {
        const InterfaceResult interface = FindInterface(name);

        if (!interface)
        {
            return minstd::unexpected(interface.result_code());
        }

        const auto reports = Ask<Report, 1>(operation, interface->number_);

        if (!reports)
        {
            return minstd::unexpected(reports.result_code());
        }

        if (reports->empty())
        {
            return minstd::unexpected(NetworkResult::BAD_REQUEST);
        }

        return (*reports)[0];
    }

    NetworkResult Tell(const Interface &interface, const NetworkConfiguration &configuration)
    {
        return ResultOf(AskNetwork({.operation = NETWORK_CONFIGURE, .interface = interface.number_}, BytesOf(configuration)));
    }

    //  Under settings_lock.  Nothing if this service has them.

    void TellNewService()
    {
        const uint32_t service = GetChannel(ChannelId::NETWORK).Server();

        if ((service == 0) || (service == service_told))
        {
            return;
        }

        service_told = service;

        for (uint32_t i = 0; i < interface_count; i++)
        {
            const Interface &interface = interfaces[i];

            for (const minstd::optional<NetworkConfiguration> &kept : {interface.settings_.ipv4_, interface.settings_.ipv6_})
            {
                const NetworkResult result = kept ? Tell(interface, *kept) : NetworkResult::SUCCESS;

                if (result != NetworkResult::SUCCESS)
                {
                    LogWarning("Network: %s could not be configured again: %s\n", interface.name_.data(), ToString(result).data());
                }
            }
        }
    }

    NetworkResult Configure(minstd::string_view name, minstd::optional<NetworkConfiguration> Settings::*family, const NetworkConfiguration &configuration)
    {
        const InterfaceResult interface = FindInterface(name);

        if (!interface)
        {
            return interface.result_code();
        }

        LockGuard locked(settings_lock);

        TellNewService();

        const NetworkResult result = Tell(*interface, configuration);

        if ((result == NetworkResult::SUCCESS) || (result == NetworkResult::NO_SERVICE))
        {
            interface->settings_.*family = configuration;
        }

        return result;
    }

    class NetworkTask : public Runnable
    {
    public:
        void Run() override
        {
            uint32_t service = 0;

            for (;;)
            {
                service = AwaitNewNetworkService(service);

                LockGuard locked(settings_lock);

                TellNewService();
            }
        }
    };

    NetworkTask network_task;

    //  The interface's MAC hashed with the board's serial number as the key: as hidden as the serial number, which
    //      nothing sends.

    minimaltcpip::stack_key::bytes_type IdentifierSecret(byte_view mac)
    {
        const uint64_t serial = GetPlatformInfo().GetBoardSerialNumber();
        minimalcrypto::chacha20_key::array_type key = {};
        minimalcrypto::chacha20_nonce::array_type nonce = {};
        minimaltcpip::stack_key::bytes_type secret = {};

        for (size_t i = 0; i < sizeof(serial); i++)
        {
            key[i] = static_cast<uint8_t>(serial >> (8 * i));
        }

        //  The address fills the block counter, then the nonce.

        byte_region(nonce).put(mac.subview(sizeof(uint32_t)));

        minimalcrypto::chacha20(minimalcrypto::chacha20_key(key), minimalcrypto::chacha20_nonce(nonce), mac.le32(0)).apply(byte_region(secret));

        return secret;
    }

    NetworkAnswer StateOf(const NetworkHandle &handle, byte_region received = {})
    {
        return AskNetwork({.operation = NETWORK_STATE, .handle = handle.Value()}, {}, received);
    }

    //  Once it is no longer NETWORK_WOULD_BLOCK, or 'timeout' has passed.

    NetworkAnswer AwaitState(const NetworkHandle &handle, milliseconds timeout, byte_region received = {})
    {
        return AwaitNetwork({.operation = NETWORK_STATE, .handle = handle.Value()}, timeout, {}, received);
    }
} // namespace

int64_t NetworkNow()
{
    return duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count();
}

void InitializeNetwork()
{
    interface_count = WiFiPresent() ? 2 : 1;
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

minstd::inplace_vector<minstd::string_view, 2> NetworkInterfaceNames()
{
    minstd::inplace_vector<minstd::string_view, 2> names;

    for (uint32_t i = 0; i < interface_count; i++)
    {
        names.push_back(interfaces[i].name_);
    }

    return names;
}

NetworkValue<NetworkInterface> GetNetworkInterface(minstd::string_view name)
{
    NetworkValue<NetworkInterface> interface = AskOf<NetworkInterface>(NETWORK_INTERFACE, name);

    if (interface)
    {
        interface->name[sizeof(interface->name) - 1] = '\0';
        interface->ipv6_count = minstd::min(interface->ipv6_count, static_cast<uint32_t>(NETWORK_INTERFACE_ADDRESSES));
    }

    return interface;
}

NetworkValue<NetworkDhcp> GetDhcpStatus(minstd::string_view name)
{
    return AskOf<NetworkDhcp>(NETWORK_DHCP, name);
}

NetworkValue<NetworkIpv6Status> GetIpv6Status(minstd::string_view name)
{
    NetworkValue<NetworkIpv6Status> status = AskOf<NetworkIpv6Status>(NETWORK_IPV6_STATUS, name);

    if (status)
    {
        status->address_count = minstd::min(status->address_count, static_cast<uint32_t>(NETWORK_INTERFACE_ADDRESSES));
        status->router_count = minstd::min(status->router_count, static_cast<uint32_t>(NETWORK_IPV6_ROUTERS));
    }

    return status;
}

NetworkValue<NetworkNeighbours> GetNeighbours(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return minstd::unexpected(interface.result_code());
    }

    return Ask<NetworkNeighbour, NetworkNeighbours::capacity()>(NETWORK_NEIGHBOURS, interface->number_);
}

NetworkValue<NetworkCounters> GetNetworkCounters()
{
    NetworkValue<NetworkCounters> counters = Ask<NetworkCounter, NetworkCounters::capacity()>(NETWORK_COUNTERS, 0);

    for (size_t i = 0; counters && (i < counters->size()); i++)
    {
        (*counters)[i].name[NETWORK_COUNTER_NAME_LENGTH - 1] = '\0';
    }

    return counters;
}

NetworkResult StartTrace(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    return interface ? ResultOf(AskNetwork({.operation = NETWORK_TRACE, .interface = interface->number_})) : interface.result_code();
}

NetworkValue<TraceText> GetTracedFrame(minstd::string_view name, uint32_t index)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return minstd::unexpected(interface.result_code());
    }

    minstd::array<uint8_t, 320> bytes;
    const NetworkAnswer answer =
        AskNetwork({.operation = NETWORK_TRACED, .interface = interface->number_, .sequence = index}, {}, byte_region(bytes));

    if (!answer.Gave(NETWORK_SUCCESS))
    {
        return minstd::unexpected(ResultOf(answer));
    }

    TraceText text;

    for (size_t i = 0; i < answer.reply_.length; i++)
    {
        text.push_back(((bytes[i] >= ' ') && (bytes[i] < 0x7F)) ? static_cast<char>(bytes[i]) : '.');
    }

    return text;
}

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const network_stack::configuration &configuration)
{
    NetworkConfiguration wanted = {.family = NETWORK_IPV4, .mode = NETWORK_STATIC, .prefix_length = configuration.prefix_length_};

    Put(configuration.ip_address_, wanted.address);
    Put(configuration.gateway_ip_address_, wanted.gateway);
    Put(configuration.dns_server_ip_address_, wanted.dns_server);

    return Configure(name, &Settings::ipv4_, wanted);
}

NetworkResult StartDhcp(minstd::string_view name)
{
    return Configure(name, &Settings::ipv4_, {.family = NETWORK_IPV4, .mode = NETWORK_AUTOMATIC});
}

NetworkResult StartIpv6(minstd::string_view name, const ipv6_settings &settings)
{
    const NetworkValue<NetworkInterface> interface = GetNetworkInterface(name);

    if (!interface && (interface.result_code() == NetworkResult::NO_SUCH_INTERFACE))
    {
        return interface.result_code();
    }

    NetworkConfiguration wanted = {.family = NETWORK_IPV6, .mode = settings.autoconfigure_ ? static_cast<uint32_t>(NETWORK_AUTOMATIC) : static_cast<uint32_t>(NETWORK_STATIC)};

    if (settings.address_)
    {
        wanted.prefix_length = settings.address_->length_;
        Put(settings.address_->ip_address_, wanted.address);
    }

    if (settings.gateway_)
    {
        Put(*settings.gateway_, wanted.gateway);
    }

    if (settings.dns_server_)
    {
        Put(*settings.dns_server_, wanted.dns_server);
    }

    if (settings.identifier_secret_ || interface)
    {
        const minimaltcpip::stack_key::bytes_type secret =
            settings.identifier_secret_ ? *settings.identifier_secret_ : IdentifierSecret(byte_view(interface->mac));

        byte_region(wanted.identifier_secret).put(byte_view(secret));
    }

    return Configure(name, &Settings::ipv6_, wanted);
}

NetworkResult StopIpv6(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return interface.result_code();
    }

    LockGuard locked(settings_lock);

    if (!interface->settings_.ipv6_)
    {
        return NetworkResult::NOT_CONFIGURED;
    }

    interface->settings_.ipv6_.reset();

    return Tell(*interface, {.family = NETWORK_IPV6, .mode = NETWORK_OFF});
}

NetworkResult DeconfigureNetworkInterface(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return interface.result_code();
    }

    LockGuard locked(settings_lock);
    const Settings settings = interface->settings_;

    if (!settings.ipv4_ && !settings.ipv6_)
    {
        return NetworkResult::NOT_CONFIGURED;
    }

    interface->settings_ = {};

    NetworkResult result = NetworkResult::SUCCESS;

    if (settings.ipv4_)
    {
        result = Tell(*interface, {.family = NETWORK_IPV4, .mode = NETWORK_OFF});

        const auto released = [&]()
        {
            const NetworkValue<NetworkInterface> now = GetNetworkInterface(name);

            return !now || (now->ipv4_mode == NETWORK_OFF);
        };

        (void)AwaitNetworkUntil(network_stack::MAX_RELEASE_WAIT + ANSWER_TIME, released);
    }

    if (settings.ipv6_)
    {
        const NetworkResult stopped = Tell(*interface, {.family = NETWORK_IPV6, .mode = NETWORK_OFF});

        result = (result == NetworkResult::SUCCESS) ? stopped : result;
    }

    return result;
}

bool NetworkInterfaceConfigured(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    LockGuard locked(settings_lock);

    return interface && interface->settings_.ipv4_;
}

PingOutcome Ping(const ip_address &destination, const PingRequest &request, milliseconds timeout, minstd::string_view zone)
{
    const uint64_t start_us = NowUs();
    const NetworkValue<uint32_t> interface = NumberOf(zone);
    PingOutcome outcome;

    if (!interface)
    {
        outcome.result_ = interface.result_code();
        return outcome;
    }

    const NetworkAnswer opened = AskNetwork({.operation = NETWORK_PING,
                                             .interface = *interface,
                                             .address = AddressOf(destination, 0),
                                             .length = request.payload_length_,
                                             .timeout_ms = static_cast<uint32_t>(timeout.count()),
                                             .sequence = request.sequence_});

    outcome.result_ = ResultOf(opened);

    if (outcome.result_ != NetworkResult::SUCCESS)
    {
        return outcome;
    }

    const NetworkHandle echo(opened.reply_.handle);
    const NetworkAnswer ended = AwaitState(echo, timeout + ANSWER_TIME);

    outcome.round_trip_us_ = NowUs() - start_us;
    outcome.result_ = ended.Gave(NETWORK_WOULD_BLOCK) ? NetworkResult::TIMED_OUT : ResultOf(ended);
    outcome.responder_ = AddressFrom(ended.reply_.address).value_or(ip_address());
    outcome.error_type_ = static_cast<uint8_t>(ended.reply_.size >> 8);
    outcome.error_code_ = static_cast<uint8_t>(ended.reply_.size);

    return outcome;
}

minstd::optional<minimaltcpip::ipv4_address> LookupOutcome::ipv4() const
{
    for (const ip_address &address : addresses_)
    {
        if (address.is_ipv4())
        {
            return address.as_ipv4();
        }
    }

    return minstd::nullopt;
}

LookupOutcome Resolve(minstd::string_view name, milliseconds timeout)
{
    LookupOutcome outcome;
    NetworkRequest request = {.operation = NETWORK_LOOKUP, .name_length = static_cast<uint32_t>(name.size())};

    if (name.size() > NETWORK_NAME_MAX)
    {
        outcome.result_ = NetworkResult::BAD_ADDRESS;
        return outcome;
    }

    memcpy(request.name, name.data(), name.size());

    const NetworkAnswer opened = AskNetwork(request);

    outcome.result_ = ResultOf(opened);

    if (outcome.result_ != NetworkResult::SUCCESS)
    {
        return outcome;
    }

    const NetworkHandle lookup(opened.reply_.handle);
    minstd::array<uint8_t, 2 * sizeof(NetworkAddress)> found;
    const NetworkAnswer ended = AwaitState(lookup, timeout, byte_region(found));

    outcome.result_ = ended.Gave(NETWORK_WOULD_BLOCK) ? NetworkResult::TIMED_OUT : ResultOf(ended);
    outcome.queries_ = ended.reply_.size;

    for (size_t i = 0; (i + 1) * sizeof(NetworkAddress) <= ended.reply_.length; i++)
    {
        NetworkAddress entry;

        memcpy(&entry, found.data() + i * sizeof(entry), sizeof(entry));

        if (const minstd::optional<ip_address> address = AddressFrom(entry); address)
        {
            outcome.addresses_.push_back(*address);
        }
    }

    if ((outcome.result_ == NetworkResult::SUCCESS) && outcome.addresses_.empty())
    {
        outcome.result_ = NetworkResult::NOT_FOUND;
    }

    return outcome;
}

NetworkValue<UdpPayload> UdpExchange(const ip_address &destination, minimaltcpip::udp_port port, byte_view request, milliseconds timeout, minstd::string_view zone)
{
    const int64_t deadline = Deadline(timeout);
    const NetworkValue<uint32_t> interface = NumberOf(zone);

    if (!interface)
    {
        return minstd::unexpected(interface.result_code());
    }

    const NetworkAnswer opened = AskNetwork({.operation = NETWORK_OPEN_UDP, .interface = *interface});

    if (!opened.Gave(NETWORK_SUCCESS))
    {
        return minstd::unexpected(ResultOf(opened));
    }

    const NetworkHandle socket(opened.reply_.handle);
    const NetworkAddress peer = AddressOf(destination, port.value());
    const NetworkAnswer sent = AskNetwork({.operation = NETWORK_SEND, .handle = socket.Value(), .address = peer}, request);

    if (!sent.Gave(NETWORK_SUCCESS))
    {
        return minstd::unexpected(ResultOf(sent));
    }

    minstd::array<uint8_t, network_stack::MAX_UDP_PAYLOAD> payload;

    for (;;)
    {
        const NetworkAnswer received = AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = socket.Value(), .length = payload.size()}, Remaining(deadline), {},
                                                    byte_region(payload));

        if (received.Gave(NETWORK_WOULD_BLOCK))
        {
            return minstd::unexpected(NetworkResult::TIMED_OUT);
        }

        const bool about_it = received.Gave(NETWORK_SUCCESS) || received.Gave(NETWORK_UNREACHABLE) || received.Gave(NETWORK_TOO_LONG);

        //  Datagrams from anywhere else are read and dropped.

        if (about_it && (memcmp(&received.reply_.address, &peer, sizeof(peer)) != 0))
        {
            continue;
        }

        if (!received.Gave(NETWORK_SUCCESS))
        {
            return minstd::unexpected(ResultOf(received));
        }

        return UdpPayload(byte_view(payload).first(received.reply_.length));
    }
}

UdpBlastResult UdpBlast(const ip_address &destination, minimaltcpip::udp_port port, size_t length, milliseconds duration, minstd::string_view zone)
{
    UdpBlastResult result = {NetworkResult::SUCCESS, 0, 0, 0};
    UdpPayload payload;

    payload.append_zeros(length);

    //  A datagram for a next hop still resolving would be held, then dropped once the few held datagrams fill.

    const PingOutcome resolved = Ping(destination, {}, RESOLUTION_TIME, zone);

    if ((resolved.result_ != NetworkResult::SUCCESS) && (resolved.result_ != NetworkResult::TIMED_OUT) && (resolved.result_ != NetworkResult::UNREACHABLE))
    {
        result.result_ = resolved.result_;
        return result;
    }

    const NetworkValue<uint32_t> interface = NumberOf(zone);
    const NetworkAnswer opened = AskNetwork({.operation = NETWORK_OPEN_UDP, .interface = interface.value_or(0U)});

    if (!opened.Gave(NETWORK_SUCCESS))
    {
        result.result_ = ResultOf(opened);
        return result;
    }

    const NetworkHandle socket(opened.reply_.handle);
    const NetworkRequest request = {.operation = NETWORK_SEND, .handle = socket.Value(), .address = AddressOf(destination, port.value())};
    const uint64_t start_us = NowUs();
    const uint64_t duration_us = static_cast<uint64_t>(duration_cast<microseconds>(duration).count());

    while (NowUs() - start_us < duration_us)
    {
        const NetworkAnswer sent = AskNetwork(request, payload.view());

        if (sent.Gave(NETWORK_SUCCESS))
        {
            result.datagrams_++;
        }
        else if (sent.Gave(NETWORK_NOT_SENT))
        {
            result.full_waits_++;
            task::Task::GetTask().SleepFor(milliseconds(1));
        }
        else
        {
            result.result_ = ResultOf(sent);
            break;
        }
    }

    result.elapsed_us_ = NowUs() - start_us;

    return result;
}

NetworkHandle &NetworkHandle::operator=(NetworkHandle &&other) noexcept
{
    if (this != &other)
    {
        Close();
        handle_ = other.handle_;
        other.handle_ = 0;
    }

    return *this;
}

NetworkHandle::~NetworkHandle()
{
    Close();
}

void NetworkHandle::Close()
{
    if (handle_ != 0)
    {
        (void)AskNetwork({.operation = NETWORK_CLOSE, .handle = handle_});
        handle_ = 0;
    }
}

TcpStream::ConnectResult TcpStream::Connect(const tcp_endpoint &remote, milliseconds timeout, minstd::string_view zone)
{
    const NetworkValue<uint32_t> interface = NumberOf(zone);

    if (!interface)
    {
        return minstd::unexpected(interface.result_code());
    }

    minstd::unique_ptr<Buffer> buffer = dynamic_new<Buffer>();

    if (!buffer)
    {
        return minstd::unexpected(NetworkResult::NO_MEMORY);
    }

    const NetworkAnswer opened =
        AskNetwork({.operation = NETWORK_CONNECT, .interface = *interface, .address = AddressOf(remote.ip_address_, remote.port_.value())});

    if (!opened.Gave(NETWORK_SUCCESS))
    {
        return minstd::unexpected(ResultOf(opened));
    }

    NetworkHandle handle(opened.reply_.handle);
    const NetworkAnswer connected = AwaitState(handle, timeout);

    if (!connected.Gave(NETWORK_SUCCESS))
    {
        return minstd::unexpected(ResultOf(connected));
    }

    return TcpStream(minstd::move(handle), minstd::move(buffer));
}

TcpStream::ConnectResult TcpStream::Connect(minstd::string_view name, tcp_port port, milliseconds timeout)
{
    const int64_t deadline = Deadline(timeout);
    const LookupOutcome resolved = Resolve(name, timeout);

    if (resolved.result_ != NetworkResult::SUCCESS)
    {
        return minstd::unexpected(resolved.result_);
    }

    const size_t last = resolved.addresses_.size() - 1;

    for (size_t i = 0; i < last; i++)
    {
        ConnectResult connected = Connect({.ip_address_ = resolved.addresses_[i], .port_ = port}, Remaining(deadline) / (last + 1 - i));

        if (connected)
        {
            return connected;
        }
    }

    return Connect({.ip_address_ = resolved.addresses_[last], .port_ = port}, Remaining(deadline));
}

TcpStream::SendResult TcpStream::Send(byte_view data, milliseconds timeout)
{
    const int64_t deadline = Deadline(timeout);
    size_t queued = 0;

    while (queued < data.length())
    {
        const NetworkAnswer sent = AwaitNetwork({.operation = NETWORK_SEND, .handle = handle_.Value()}, Remaining(deadline),
                                                data.subview(queued, NETWORK_DATA_SIZE));

        if (!sent.Gave(NETWORK_SUCCESS))
        {
            if (queued == 0)
            {
                return minstd::unexpected(ResultOf(sent));
            }

            break;
        }

        queued += minstd::min(static_cast<size_t>(sent.reply_.size), data.length() - queued);
    }

    return queued;
}

TcpStream::ReceiveResult TcpStream::Receive(milliseconds timeout)
{
    const NetworkAnswer received =
        AwaitNetwork({.operation = NETWORK_RECEIVE, .handle = handle_.Value(), .length = NETWORK_DATA_SIZE}, timeout, {}, byte_region(*received_));

    if (!received.Gave(NETWORK_SUCCESS))
    {
        return minstd::unexpected(ResultOf(received));
    }

    return byte_view(*received_).first(received.reply_.length);
}

NetworkResult TcpStream::Shutdown()
{
    const NetworkAnswer shut = AskNetwork({.operation = NETWORK_SHUTDOWN, .handle = handle_.Value()});

    //  Closed: this end had finished before, or the connection has ended, which its state tells apart.

    return ResultOf(shut.Gave(NETWORK_CLOSED) ? StateOf(handle_) : shut);
}

NetworkResult TcpStream::AwaitClose(milliseconds timeout)
{
    NetworkAnswer state;

    const bool ended = AwaitNetworkUntil(timeout, [&]()
                                         {
                                             state = StateOf(handle_);
                                             return !state.Gave(NETWORK_SUCCESS) && !state.Gave(NETWORK_WOULD_BLOCK);
                                         });

    if (!ended)
    {
        return NetworkResult::WOULD_BLOCK;
    }

    return state.Gave(NETWORK_ENDED) ? NetworkResult::SUCCESS : ResultOf(state);
}

void TcpStream::Abort()
{
    (void)AskNetwork({.operation = NETWORK_ABORT, .handle = handle_.Value()});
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
            return minstd::unexpected(NetworkResult::NO_MEMORY);
        }

        minstd::unique_ptr<TcpReply> reply(new (memory) TcpReply(), resource);

        const int64_t deadline = Deadline(timeout);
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
            return minstd::unexpected(NetworkResult::WOULD_BLOCK);
        }

        const NetworkResult shut = stream->Shutdown();

        if (shut != NetworkResult::SUCCESS)
        {
            return minstd::unexpected(shut);
        }

        for (;;)
        {
            const TcpStream::ReceiveResult received = stream->Receive(Remaining(deadline));

            if (!received)
            {
                if (received.result_code() != NetworkResult::ENDED)
                {
                    return minstd::unexpected(received.result_code());
                }

                break;
            }

            reply->append(*received);
        }

        const NetworkResult closed = stream->AwaitClose(Remaining(deadline));

        if (closed != NetworkResult::SUCCESS)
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
    TcpTransferResult result = {NetworkResult::SUCCESS, 0, 0, 0};
    const auto zeros = dynamic_new<minstd::array<uint8_t, NETWORK_DATA_SIZE>>();

    if (!zeros)
    {
        result.result_ = NetworkResult::NO_MEMORY;
        return result;
    }

    TcpStream::ConnectResult stream = TcpStream::Connect(remote, BLAST_CONNECT_TIMEOUT, zone);

    if (!stream)
    {
        result.result_ = stream.result_code();
        return result;
    }

    result.connections_ = 1;

    const uint64_t start_us = NowUs();
    const int64_t deadline = Deadline(duration);

    while (NetworkNow() < deadline)
    {
        const TcpStream::SendResult sent = stream->Send(byte_view(*zeros), Remaining(deadline));

        if (!sent)
        {
            result.result_ = (sent.result_code() == NetworkResult::WOULD_BLOCK) ? NetworkResult::SUCCESS : sent.result_code();
            break;
        }

        result.bytes_ += *sent;
    }

    if (result.result_ == NetworkResult::SUCCESS)
    {
        result.result_ = stream->Shutdown();
    }

    if (result.result_ == NetworkResult::SUCCESS)
    {
        result.result_ = stream->AwaitClose(BLAST_CLOSE_TIMEOUT);
    }

    result.elapsed_us_ = NowUs() - start_us;

    return result;
}

TcpTransferResult TcpSink(tcp_port port, milliseconds duration)
{
    TcpTransferResult result = {NetworkResult::SUCCESS, 0, 0, 0};
    auto dropped = dynamic_new<minstd::array<uint8_t, NETWORK_DATA_SIZE>>();

    if (!dropped)
    {
        result.result_ = NetworkResult::NO_MEMORY;
        return result;
    }

    const NetworkAnswer opened = AskNetwork({.operation = NETWORK_LISTEN, .address = {.family = 0, .port = port.value(), .bytes = {}}});

    if (!opened.Gave(NETWORK_SUCCESS))
    {
        result.result_ = ResultOf(opened);
        return result;
    }

    const NetworkHandle listener(opened.reply_.handle);
    minstd::array<NetworkHandle, MAX_SINK_CONNECTIONS> connections;
    const uint64_t start_us = NowUs();

    //  Each connection is read until its peer finishes, then finished from this end, and let go once it has closed.  A
    //      slot let go takes the next connection waiting at once.

    const auto serve = [&](NetworkHandle &connection)
    {
        for (;;)
        {
            if (connection.Value() == 0)
            {
                const NetworkAnswer accepted = AskNetwork({.operation = NETWORK_ACCEPT, .handle = listener.Value()});

                if (!accepted.Gave(NETWORK_SUCCESS))
                {
                    return;
                }

                connection = NetworkHandle(accepted.reply_.handle);
                result.connections_++;
            }

            NetworkAnswer read;

            do
            {
                read = AskNetwork({.operation = NETWORK_RECEIVE, .handle = connection.Value(), .length = NETWORK_DATA_SIZE}, {}, byte_region(*dropped));
                result.bytes_ += read.reply_.length;
            } while (read.Gave(NETWORK_SUCCESS));

            if (read.Gave(NETWORK_WOULD_BLOCK))
            {
                return;
            }

            if (read.Gave(NETWORK_ENDED))
            {
                (void)AskNetwork({.operation = NETWORK_SHUTDOWN, .handle = connection.Value()});

                if (StateOf(connection).Gave(NETWORK_SUCCESS))
                {
                    return;
                }
            }

            connection = NetworkHandle();
        }
    };

    (void)AwaitNetworkUntil(duration, [&]()
                            {
                                for (NetworkHandle &connection : connections)
                                {
                                    serve(connection);
                                }

                                return false;
                            });

    result.elapsed_us_ = NowUs() - start_us;

    return result;
}

minstd::string_view ToString(NetworkResult result)
{
    switch (result)
    {
    case NetworkResult::SUCCESS:
        return "success";
    case NetworkResult::WOULD_BLOCK:
        return "timed out";
    case NetworkResult::BAD_REQUEST:
        return "refused by the network service";
    case NetworkResult::BAD_HANDLE:
        return "not open";
    case NetworkResult::STALE_HANDLE:
        return "the network service was restarted";
    case NetworkResult::NOT_PERMITTED:
        return "not permitted";
    case NetworkResult::NO_ROOM:
        return "too many in use";
    case NetworkResult::NO_SUCH_INTERFACE:
        return "no such interface";
    case NetworkResult::BAD_ADDRESS:
        return "bad address";
    case NetworkResult::NO_ROUTE:
        return "no route";
    case NetworkResult::AMBIGUOUS_LINK:
        return "link-local: name the interface, ADDRESS%INTERFACE";
    case NetworkResult::PORT_IN_USE:
        return "port in use";
    case NetworkResult::TOO_LONG:
        return "too long for the interface";
    case NetworkResult::NOT_SENT:
        return "refused by the interface";
    case NetworkResult::ENDED:
        return "ended by the peer";
    case NetworkResult::CLOSED:
        return "closed";
    case NetworkResult::REFUSED:
        return "refused";
    case NetworkResult::RESET:
        return "reset";
    case NetworkResult::UNREACHABLE:
        return "unreachable";
    case NetworkResult::TIMED_OUT:
        return "timed out";
    case NetworkResult::ADDRESS_LOST:
        return "its address went out of use";
    case NetworkResult::NOT_FOUND:
        return "not found";
    case NetworkResult::NO_SERVER:
        return "no DNS server";
    case NetworkResult::SERVER_FAILED:
        return "the DNS server failed";
    case NetworkResult::BUSY:
        return "still giving its lease back";
    case NetworkResult::UNRESOLVED:
        return "next hop did not answer";
    case NetworkResult::BAD_PREFIX:
        return "bad prefix";
    case NetworkResult::BAD_GATEWAY:
        return "bad gateway";
    case NetworkResult::BAD_DNS_SERVER:
        return "bad DNS server";
    case NetworkResult::MTU_TOO_SMALL:
        return "MTU below IPv6's 1280";
    case NetworkResult::NO_SERVICE:
        return "the network service isn't running";
    case NetworkResult::NOT_CONFIGURED:
        return "not configured";
    case NetworkResult::NO_MEMORY:
        return "no memory";
    }

    return "unknown";
}
