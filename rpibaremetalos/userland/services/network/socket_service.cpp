// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "socket_service.h"

#include <string.h>

#include <algorithm>
#include <string_view>
#include <utility>

#include "frame_text.h"
#include "interface_report.h"
#include "net/address_conversion.h"
#include "network_rights.h"
#include "network_state_layout.h"

namespace
{
    using minimaltcpip::attached_interface;
    using minimaltcpip::completion_event;
    using minimaltcpip::completion_events;
    using minimaltcpip::control_block_id;
    using minimaltcpip::control_block_kind;
    using minimaltcpip::ip_address;
    using minimaltcpip::ipv6_address;
    using minimaltcpip::network_stack;
    using minimaltcpip::tcp_connection;
    using minimaltcpip::tcp_connection_result_code;
    using minimaltcpip::tcp_ending;
    using minimaltcpip::tcp_port;
    using minimaltcpip::tcp_state;
    using minimaltcpip::udp_port;
    using minimaltcpip::udp_socket;
    using minstd::byte_region;
    using minstd::byte_view;

    //  The structs of network.h, as they are.

    template <typename Struct>
    byte_view ViewOf(const Struct &value)
    {
        return byte_view(reinterpret_cast<const uint8_t *>(&value), sizeof(value));
    }

    template <typename Struct>
    byte_region RegionOf(Struct &value)
    {
        return byte_region(reinterpret_cast<uint8_t *>(&value), sizeof(value));
    }

    NetworkReply Answer(int32_t result)
    {
        return NetworkReply{.result = result, .length = 0, .handle = 0, .size = 0, .address = {}};
    }

    int32_t ResultOf(network_stack::connect_tcp_result_code code)
    {
        using Code = network_stack::connect_tcp_result_code;

        switch (code)
        {
        case Code::SUCCESS:
            return NETWORK_SUCCESS;
        case Code::BAD_LOCAL_ADDRESS:
        case Code::NO_ROUTE:
            return NETWORK_NO_ROUTE;
        case Code::AMBIGUOUS_LINK:
            return NETWORK_AMBIGUOUS_LINK;
        case Code::NO_FREE_CONNECTION:
            return NETWORK_NO_ROOM;
        case Code::BAD_DESTINATION:
            return NETWORK_BAD_ADDRESS;
        case Code::BAD_PORT:
        case Code::BAD_TIMEOUT:
            break;
        }

        return NETWORK_BAD_REQUEST;
    }

    int32_t ResultOf(network_stack::listen_tcp_result_code code)
    {
        using Code = network_stack::listen_tcp_result_code;

        switch (code)
        {
        case Code::SUCCESS:
            return NETWORK_SUCCESS;
        case Code::PORT_IN_USE:
            return NETWORK_PORT_IN_USE;
        case Code::NO_FREE_LISTENER:
            return NETWORK_NO_ROOM;
        case Code::BAD_PORT:
            break;
        }

        return NETWORK_BAD_REQUEST;
    }

    int32_t ResultOf(network_stack::send_udp_result_code code)
    {
        using Code = network_stack::send_udp_result_code;

        switch (code)
        {
        case Code::SUCCESS:
            return NETWORK_SUCCESS;
        case Code::TOO_LONG:
            return NETWORK_TOO_LONG;
        case Code::BAD_DESTINATION:
            return NETWORK_BAD_ADDRESS;
        case Code::NO_ROUTE:
            return NETWORK_NO_ROUTE;
        case Code::AMBIGUOUS_LINK:
            return NETWORK_AMBIGUOUS_LINK;
        case Code::NOT_SENT:
            return NETWORK_NOT_SENT;
        case Code::CLOSED:
            return NETWORK_CLOSED;
        case Code::BAD_PORT:
            break;
        }

        return NETWORK_BAD_REQUEST;
    }

    int32_t ResultOf(network_stack::start_echo_result_code code)
    {
        using Code = network_stack::start_echo_result_code;

        switch (code)
        {
        case Code::SUCCESS:
            return NETWORK_SUCCESS;
        case Code::TOO_LONG:
            return NETWORK_TOO_LONG;
        case Code::NO_FREE_SLOT:
            return NETWORK_NO_ROOM;
        case Code::BAD_DESTINATION:
            return NETWORK_BAD_ADDRESS;
        case Code::NO_ROUTE:
            return NETWORK_NO_ROUTE;
        case Code::AMBIGUOUS_LINK:
            return NETWORK_AMBIGUOUS_LINK;
        case Code::NOT_SENT:
            return NETWORK_NOT_SENT;
        case Code::BAD_TIMEOUT:
            break;
        }

        return NETWORK_BAD_REQUEST;
    }

    int32_t ResultOf(tcp_ending ending)
    {
        switch (ending)
        {
        case tcp_ending::OPEN:
            return NETWORK_SUCCESS;
        case tcp_ending::CLOSED:
            return NETWORK_ENDED;
        case tcp_ending::REFUSED:
            return NETWORK_REFUSED;
        case tcp_ending::RESET:
            return NETWORK_RESET;
        case tcp_ending::TIMED_OUT:
            return NETWORK_TIMED_OUT;
        case tcp_ending::ABORTED:
            return NETWORK_CLOSED;
        case tcp_ending::ADDRESS_LOST:
            return NETWORK_ADDRESS_LOST;
        case tcp_ending::UNREACHABLE:
            return NETWORK_UNREACHABLE;
        }

        return NETWORK_CLOSED;
    }

    int32_t ResultOf(network_stack::lookup_state state)
    {
        using State = network_stack::lookup_state;

        switch (state)
        {
        case State::WAITING:
            return NETWORK_WOULD_BLOCK;
        case State::RESOLVED:
            return NETWORK_SUCCESS;
        case State::NOT_FOUND:
            return NETWORK_NOT_FOUND;
        case State::SERVER_FAILED:
        case State::TRUNCATED:
            return NETWORK_SERVER_FAILED;
        case State::SERVER_UNREACHABLE:
            return NETWORK_UNREACHABLE;
        case State::TIMED_OUT:
            return NETWORK_TIMED_OUT;
        case State::NO_SERVER:
            return NETWORK_NO_SERVER;
        case State::BAD_NAME:
            return NETWORK_BAD_ADDRESS;
        case State::CLOSED:
            break;
        }

        return NETWORK_CLOSED;
    }

    int32_t ResultOf(network_stack::echo_state state)
    {
        using State = network_stack::echo_state;

        switch (state)
        {
        case State::WAITING:
            return NETWORK_WOULD_BLOCK;
        case State::REPLIED:
            return NETWORK_SUCCESS;
        case State::UNREACHABLE:
            return NETWORK_UNREACHABLE;
        case State::UNRESOLVED:
            return NETWORK_UNRESOLVED;
        case State::NOT_SENT:
            return NETWORK_NOT_SENT;
        case State::TIMED_OUT:
            return NETWORK_TIMED_OUT;
        case State::CLOSED:
            break;
        }

        return NETWORK_CLOSED;
    }

    int32_t ResultOf(minimaltcpip::interface_result_code code)
    {
        using Code = minimaltcpip::interface_result_code;

        return (code == Code::SUCCESS) ? NETWORK_SUCCESS : (code == Code::RELEASING) ? NETWORK_BUSY : NETWORK_BAD_REQUEST;
    }

    int32_t ResultOf(minimaltcpip::configure_result_code code)
    {
        using Code = minimaltcpip::configure_result_code;

        switch (code)
        {
        case Code::SUCCESS:
            return NETWORK_SUCCESS;
        case Code::BAD_PREFIX:
            return NETWORK_BAD_PREFIX;
        case Code::BAD_ADDRESS:
            return NETWORK_BAD_ADDRESS;
        case Code::BAD_GATEWAY:
            return NETWORK_BAD_GATEWAY;
        case Code::BAD_DNS_SERVER:
            return NETWORK_BAD_DNS_SERVER;
        case Code::RELEASING:
            return NETWORK_BUSY;
        case Code::DETACHED:
            break;
        }

        return NETWORK_BAD_REQUEST;
    }

    int32_t ResultOf(minimaltcpip::start_ipv6_result_code code)
    {
        using Code = minimaltcpip::start_ipv6_result_code;

        switch (code)
        {
        case Code::SUCCESS:
            return NETWORK_SUCCESS;
        case Code::BAD_PREFIX:
            return NETWORK_BAD_PREFIX;
        case Code::BAD_ADDRESS:
            return NETWORK_BAD_ADDRESS;
        case Code::BAD_GATEWAY:
            return NETWORK_BAD_GATEWAY;
        case Code::BAD_DNS_SERVER:
            return NETWORK_BAD_DNS_SERVER;
        case Code::MTU_TOO_SMALL:
            return NETWORK_MTU_TOO_SMALL;
        case Code::DETACHED:
            break;
        }

        return NETWORK_BAD_REQUEST;
    }

    int32_t ConfigureIpv4(attached_interface &interface, const NetworkConfiguration &wanted)
    {
        if (wanted.mode == NETWORK_OFF)
        {
            return ResultOf(interface.begin_release().result_code());
        }

        if (wanted.mode == NETWORK_AUTOMATIC)
        {
            return ResultOf(interface.start_dhcp().result_code());
        }

        return ResultOf(interface.configure({.ip_address_ = Ipv4From(wanted.address),
                                             .prefix_length_ = wanted.prefix_length,
                                             .gateway_ip_address_ = Ipv4From(wanted.gateway),
                                             .dns_server_ip_address_ = Ipv4From(wanted.dns_server)})
                            .result_code());
    }

    minstd::optional<ipv6_address> Ipv6Unless0(const uint8_t (&bytes)[16])
    {
        const ipv6_address address = Ipv6From(bytes);

        return address.is_unspecified() ? minstd::optional<ipv6_address>() : minstd::optional<ipv6_address>(address);
    }

    int32_t ConfigureIpv6(attached_interface &interface, const NetworkConfiguration &wanted)
    {
        if (wanted.mode == NETWORK_OFF)
        {
            return ResultOf(interface.stop_ipv6().result_code());
        }

        const minstd::optional<ipv6_address> address = Ipv6Unless0(wanted.address);
        minimaltcpip::ipv6_settings settings;

        settings.autoconfigure_ = (wanted.mode == NETWORK_AUTOMATIC);
        settings.gateway_ = Ipv6Unless0(wanted.gateway);
        settings.dns_server_ = Ipv6Unless0(wanted.dns_server);

        if (address || (wanted.mode == NETWORK_STATIC))
        {
            settings.address_ = minimaltcpip::ipv6_prefix{.ip_address_ = Ipv6From(wanted.address), .length_ = wanted.prefix_length};
        }

        minimaltcpip::stack_key::bytes_type secret;

        static_assert(sizeof(secret) == sizeof(wanted.identifier_secret));
        memcpy(secret.data(), wanted.identifier_secret, sizeof(secret));

        if (secret != minimaltcpip::stack_key::bytes_type{})
        {
            settings.identifier_secret_ = secret;
        }

        return ResultOf(interface.start_ipv6(settings).result_code());
    }

    bool MakesSense(const NetworkRequest &request)
    {
        return (request.length <= NETWORK_DATA_SIZE) && ((request.flags & ~static_cast<uint32_t>(NETWORK_FLAGS)) == 0) &&
               (request.name_length <= NETWORK_NAME_MAX) && (request.address.port <= tcp_port::MAX_VALUE);
    }

    //  How many of each kind an EL0 client may have: half, so that none can keep the others from the network.

    constexpr uint32_t Half(uint32_t all)
    {
        return (all + 1) / 2;
    }
} // namespace

bool SocketService::AddInterface(minimaltcpip::network_interface &device)
{
    network_stack::attach_result attached = stack_.attach(device);

    if (!attached)
    {
        return false;
    }

    interfaces_[interface_count_++].emplace(Interface{.device_ = device, .attached_ = minstd::move(*attached)});

    return true;
}

//  What the stack passes on follows its limits (kernel/config/minimaltcpip_config.h) too.

static_assert((NETWORK_STATE_LAYOUT == 2) && (network_stack::STATE_LAYOUT == 1) && (minimaltcpip::network_stack_limits::SIGNATURE == 0xA8CEDFBA),
              "the state's layout has changed: raise NETWORK_STATE_LAYOUT, then follow it here");

//  Puts each owner the stack restored into the slot that had it.  One that no slot had is closed.

class SocketService::RestoredOwners final : public minimaltcpip::restored_owners
{
public:
    explicit RestoredOwners(SocketTable &sockets)
        : sockets_(sockets)
    {
    }

    void Expect(size_t slot, const control_block_id &id)
    {
        ids_[slot] = id;
    }

    void take(minimaltcpip::tcp_listener &&listener) override
    {
        Give(minstd::move(listener), &Socket::listener_);
    }

    void take(tcp_connection &&connection) override
    {
        Give(minstd::move(connection), &Socket::connection_);
    }

private:
    SocketTable &sockets_;
    minstd::array<control_block_id, MAX_HANDLES> ids_ = {};

    template <typename Owner>
    void Give(Owner &&owner, minstd::optional<Owner> Socket::*place)
    {
        for (size_t slot = 0; slot < MAX_HANDLES; slot++)
        {
            if (sockets_.RecordOf(slot).used_ && (ids_[slot] == owner.id()) && !(sockets_.ItemAt(slot).*place))
            {
                (sockets_.ItemAt(slot).*place).emplace(minstd::move(owner));
                return;
            }
        }
    }
};

void SocketService::Save(minimaltcpip::state_sink &sink)
{
    minimaltcpip::state_writer archive(sink);

    archive(sockets_.Instance(), interface_count_);

    for (uint32_t i = 0; i < interface_count_; i++)
    {
        for (const minstd::optional<NetworkConfiguration> &told : interfaces_[i]->told_)
        {
            archive(told.has_value());
            archive.bytes(told ? ViewOf(*told) : byte_view());
        }
    }

    for (size_t slot = 0; slot < MAX_HANDLES; slot++)
    {
        const SocketTable::SlotRecord record = sockets_.RecordOf(slot);
        const Socket &socket = sockets_.ItemAt(slot);

        archive(record.generation_, record.client_, record.used_);
        archive.enumeration(socket.kind_, Kind::LOST);

        if (IsTcp(socket.kind_))
        {
            const control_block_id id = socket.connection_ ? socket.connection_->id() : socket.listener_->id();

            archive(id.slot_, id.generation_);
        }

        if (KeepsRequest(socket.kind_))
        {
            archive.bytes(ViewOf(socket.opened_by_));
        }
    }

    stack_.save(sink);
}

bool SocketService::Restore(minimaltcpip::state_source &source)
{
    minimaltcpip::state_reader archive(source);
    RestoredOwners owners(sockets_);
    uint32_t instance = 0;

    archive(instance);

    if (!ReadHandles(archive, owners) || !stack_.restore(source, owners))
    {
        ForgetHandles();
        return false;
    }

    sockets_.TakeOver(instance);

    sockets_.ForEach([this](uint32_t, uint64_t, Socket &socket)
                     {
                         const bool there = IsTcp(socket.kind_) ? (socket.connection_ || socket.listener_)
                                                                : (StartsAgain(socket.kind_) && (Start(socket) == NETWORK_SUCCESS));

                         socket.kind_ = there ? socket.kind_ : Kind::LOST;
                         socket.events_ = NETWORK_READABLE | NETWORK_WRITABLE | NETWORK_SETTLED;
                     });

    //  The stack doesn't pass on what its owners weren't told yet, so each client looks at all it has.

    tell_everyone_ = true;

    return true;
}

//  Of a slot in use, all but what the stack or Start() gives.

bool SocketService::ReadHandles(minimaltcpip::state_reader &archive, RestoredOwners &owners)
{
    uint32_t interface_count = 0;

    archive(interface_count);
    archive.require(interface_count == interface_count_);

    for (uint32_t i = 0; archive.ok() && (i < interface_count_); i++)
    {
        for (minstd::optional<NetworkConfiguration> &told : interfaces_[i]->told_)
        {
            bool was_told = false;

            archive(was_told);

            if (was_told)
            {
                archive.bytes(RegionOf(told.emplace()));
            }
        }

        interfaces_[i]->resumed_ = {true, true};
    }

    for (size_t slot = 0; archive.ok() && (slot < MAX_HANDLES); slot++)
    {
        SocketTable::SlotRecord record = {};
        Socket socket;

        archive(record.generation_, record.client_, record.used_);
        archive.enumeration(socket.kind_, Kind::LOST);

        if (IsTcp(socket.kind_))
        {
            control_block_id id{.kind_ = (socket.kind_ == Kind::CONNECTION) ? control_block_kind::TCP_CONNECTION : control_block_kind::TCP_LISTENER};

            archive(id.slot_, id.generation_);
            owners.Expect(slot, id);
        }

        if (KeepsRequest(socket.kind_))
        {
            archive.bytes(RegionOf(socket.opened_by_));
        }

        archive.require((record.generation_ <= HANDLE_GENERATION_MAX) && (record.used_ == (socket.kind_ != Kind::NONE)) && MakesSense(socket.opened_by_));

        if (archive.ok())
        {
            sockets_.Restore(slot, record, minstd::move(socket));
        }
    }

    return archive.ok();
}

void SocketService::ForgetHandles()
{
    for (size_t slot = 0; slot < MAX_HANDLES; slot++)
    {
        sockets_.Restore(slot, {}, Socket());
    }

    for (uint32_t i = 0; i < interface_count_; i++)
    {
        interfaces_[i]->told_ = {};
        interfaces_[i]->resumed_ = {};
    }
}

NetworkReply SocketService::Serve(uint32_t client, const ClientScopes &scopes, const NetworkRequest &request, uint64_t data_length)
{
    if ((data_length > data_.length()) || !MakesSense(request))
    {
        return Answer(NETWORK_BAD_REQUEST);
    }

    switch (request.operation)
    {
    case NETWORK_CONFIGURE:
    case NETWORK_TRACE:
    case NETWORK_TRACED:
        if (!scopes.Unlimited())
        {
            return Answer(NETWORK_NOT_PERMITTED);
        }
        break;

    case NETWORK_INTERFACE:
    case NETWORK_DHCP:
    case NETWORK_IPV6_STATUS:
    case NETWORK_NEIGHBOURS:
    case NETWORK_COUNTERS:
    case NETWORK_CONNECT:
    case NETWORK_LISTEN:
    case NETWORK_OPEN_UDP:
    case NETWORK_LOOKUP:
    case NETWORK_PING:
    {
        const uint32_t connections = (request.operation == NETWORK_CONNECT) ? CountOf(client, Kind::CONNECTION) + 1 : 0;
        const int32_t checked = CheckNetworkUse(scopes, {.operation_ = request.operation, .port_ = request.address.port, .connections_ = connections});

        if (checked != NETWORK_SUCCESS)
        {
            return Answer(checked);
        }
        break;
    }

    //  Of what the client has open already, and Accept() checks its listener's port.

    default:
        break;
    }

    switch (request.operation)
    {
    case NETWORK_INTERFACE:
        return DescribeInterface(request.interface);
    case NETWORK_CONFIGURE:
        return Configure(request.interface, data_length);
    case NETWORK_DHCP:
    case NETWORK_IPV6_STATUS:
    case NETWORK_NEIGHBOURS:
    case NETWORK_TRACE:
    case NETWORK_TRACED:
        return DescribeState(request);
    case NETWORK_COUNTERS:
        return ListCounters();
    case NETWORK_CONNECT:
        return Connect(client, request);
    case NETWORK_LISTEN:
        return Listen(client, request);
    case NETWORK_ACCEPT:
        return Accept(client, scopes, request.handle);
    case NETWORK_OPEN_UDP:
        return Open(client, Kind::UDP, request);
    case NETWORK_LOOKUP:
        return Open(client, Kind::LOOKUP, request);
    case NETWORK_PING:
        return Open(client, Kind::PING, request);
    case NETWORK_EVENTS:
        return ListEvents(client);
    default:
        break;
    }

    SocketTable::find_result found = sockets_.Find(client, request.handle);

    if (!found)
    {
        return Answer((found.result_code() == handle_result_code::STALE_HANDLE) ? NETWORK_STALE_HANDLE : NETWORK_BAD_HANDLE);
    }

    Socket &socket = *found;

    if ((socket.kind_ == Kind::LOST) && (request.operation != NETWORK_CLOSE))
    {
        return Answer(NETWORK_CLOSED);
    }

    switch (request.operation)
    {
    case NETWORK_SEND:
        return Send(socket, request, data_length);
    case NETWORK_RECEIVE:
        return Receive(socket, request.length);
    case NETWORK_STATE:
        return State(socket);
    case NETWORK_CLOSE:
        sockets_.Remove(client, request.handle);
        return Answer(NETWORK_SUCCESS);
    default:
        break;
    }

    if ((request.operation != NETWORK_SHUTDOWN) && (request.operation != NETWORK_ABORT))
    {
        return Answer(NETWORK_BAD_REQUEST);
    }

    if (!socket.connection_)
    {
        return Answer(NETWORK_BAD_HANDLE);
    }

    if (request.operation == NETWORK_ABORT)
    {
        socket.connection_->abort();
        return Answer(NETWORK_SUCCESS);
    }

    return Answer(socket.connection_->shutdown() ? NETWORK_SUCCESS : NETWORK_CLOSED);
}

uint32_t SocketService::NewEvents(Socket &socket)
{
    completion_events events;

    switch (socket.kind_)
    {
    case Kind::CONNECTION:
        events = socket.connection_->take_events();
        break;
    case Kind::LISTENER:
        events = socket.listener_->take_events();
        break;
    case Kind::UDP:
        events = socket.udp_->take_events();
        break;
    case Kind::LOOKUP:
        events = socket.lookup_->take_events();
        break;
    case Kind::PING:
        events = socket.echo_->take_events();
        break;
    case Kind::NONE:
    case Kind::LOST:
        break;
    }

    const bool readable = events.contains(completion_event::RECEIVED) || events.contains(completion_event::ACCEPTABLE) ||
                          events.contains(completion_event::ERROR_REPORTED);
    const bool writable = events.contains(completion_event::CONNECTED) || events.contains(completion_event::SENDABLE);

    return (readable ? NETWORK_READABLE : 0) | (writable ? NETWORK_WRITABLE : 0) | (events.contains(completion_event::SETTLED) ? NETWORK_SETTLED : 0);
}

void SocketService::CollectInterfaceEvents()
{
    for (uint32_t i = 0; i < interface_count_; i++)
    {
        interface_changed_ = !interfaces_[i]->attached_.take_events().empty() || interface_changed_;
    }
}

SocketService::GroupResult SocketService::Group(uint32_t interface)
{
    if (interface == 0)
    {
        return stack_.interfaces();
    }

    if (interface > interface_count_)
    {
        return minstd::unexpected(minstd::simple_success_or_failure::FAILURE);
    }

    network_stack::group_result group = stack_.group({interfaces_[interface - 1]->attached_});

    if (!group)
    {
        return minstd::unexpected(minstd::simple_success_or_failure::FAILURE);
    }

    return *group;
}

uint32_t SocketService::CountOf(uint32_t client, Kind kind)
{
    uint32_t open = 0;

    sockets_.ForEach([&](uint32_t owner, uint64_t, const Socket &socket) { open += ((owner == client) && (socket.kind_ == kind)) ? 1 : 0; });

    return open;
}

//  The kernel is one client for all its tasks, so only the stack's own limits hold for it.

bool SocketService::MayOpen(uint32_t client, Kind kind)
{
    using namespace minimaltcpip::network_stack_limits;

    if (client == CHANNEL_KERNEL_CLIENT)
    {
        return true;
    }

    const uint32_t most = (kind == Kind::CONNECTION)  ? Half(MAX_TCP_CONNECTIONS)
                          : (kind == Kind::LISTENER) ? Half(MAX_TCP_LISTENERS)
                          : (kind == Kind::UDP)      ? Half(MAX_UDP_SOCKETS)
                          : (kind == Kind::LOOKUP)   ? Half(MAX_LOOKUPS)
                                                     : Half(MAX_ECHOES);

    return CountOf(client, kind) < most;
}

NetworkReply SocketService::Added(uint32_t client, Socket &&socket)
{
    const SocketTable::add_result added = sockets_.Add(client, minstd::move(socket));

    if (!added)
    {
        return Answer(NETWORK_NO_ROOM);
    }

    NetworkReply reply = Answer(NETWORK_SUCCESS);

    reply.handle = *added;

    return reply;
}

NetworkReply SocketService::DescribeInterface(uint32_t interface)
{
    if ((interface == 0) || (interface > interface_count_))
    {
        return Answer(NETWORK_NO_SUCH_INTERFACE);
    }

    const Interface &found = *interfaces_[interface - 1];
    const minimaltcpip::network_interface &device = found.device_.get();
    const minimaltcpip::mac_address mac = device.address();
    NetworkInterface description = {};

    memcpy(description.name, device.name().data(), minstd::min(device.name().size(), sizeof(description.name) - 1));
    memcpy(description.mac, mac.bytes().data(), sizeof(description.mac));
    description.link_up = device.link_up() ? 1 : 0;
    description.mtu = device.mtu().value_or(0);

    if (const auto status = found.attached_.address_status(); status)
    {
        description.ipv4.state = AddressStateOf(*status);
    }

    description.ipv4_mode = found.attached_.dhcp()                               ? NETWORK_AUTOMATIC
                            : (description.ipv4.state != NETWORK_ADDRESS_NONE) ? NETWORK_STATIC
                                                                               : NETWORK_OFF;

    if (const auto configuration = found.attached_.configuration(); configuration)
    {
        Put(configuration->ip_address_, description.ipv4.bytes);
        description.ipv4.prefix_length = configuration->prefix_length_;
        Put(configuration->gateway_ip_address_, description.gateway);
        Put(configuration->dns_server_ip_address_, description.dns_server);
    }

    if (const auto ipv6 = found.attached_.ipv6(); ipv6)
    {
        for (const auto &entry : ipv6->addresses_)
        {
            if (description.ipv6_count < NETWORK_INTERFACE_ADDRESSES)
            {
                NetworkInterfaceAddress &address = description.ipv6[description.ipv6_count++];

                Put(entry.prefix_.ip_address_, address.bytes);
                address.prefix_length = entry.prefix_.length_;
                address.state = AddressStateOf(entry);
            }
        }
    }

    const minimaltcpip::interface_counters counters = device.counters();

    description.frames_received = counters.frames_received_;
    description.bytes_received = counters.bytes_received_;
    description.frames_sent = counters.frames_sent_;
    description.bytes_sent = counters.bytes_sent_;

    NetworkReply reply = Answer(NETWORK_SUCCESS);

    AppendTo(reply, description);

    return reply;
}

NetworkReply SocketService::DescribeState(const NetworkRequest &request)
{
    if ((request.interface == 0) || (request.interface > interface_count_))
    {
        return Answer(NETWORK_NO_SUCH_INTERFACE);
    }

    const Interface &found = *interfaces_[request.interface - 1];
    NetworkReply reply = Answer(NETWORK_SUCCESS);

    if (request.operation == NETWORK_DHCP)
    {
        const auto status = found.attached_.dhcp();

        if (!status)
        {
            return Answer(NETWORK_NOT_FOUND);
        }

        AppendTo(reply, ReportOf(*status));
    }
    else if (request.operation == NETWORK_IPV6_STATUS)
    {
        if (const auto status = found.attached_.ipv6(); status)
        {
            AppendTo(reply, ReportOf(*status));
        }
    }
    else if (request.operation == NETWORK_NEIGHBOURS)
    {
        const auto add = [&](const auto &entry) { AppendTo(reply, ReportOf(entry)); };

        if (const auto ipv4 = found.attached_.neighbours(); ipv4)
        {
            ipv4->for_each(add);
        }

        if (const auto ipv6 = found.attached_.ipv6_neighbours(); ipv6)
        {
            ipv6->for_each(add);
        }
    }
    else
    {
        return Trace(request, found.device_.get());
    }

    return reply;
}

NetworkReply SocketService::Trace(const NetworkRequest &request, minimaltcpip::network_interface &device)
{
    if (request.operation == NETWORK_TRACE)
    {
        return Answer(device.start_trace() ? NETWORK_SUCCESS : NETWORK_BAD_REQUEST);
    }

    const auto frame = device.traced_frame(request.sequence);

    if (!frame)
    {
        return Answer(NETWORK_NOT_FOUND);
    }

    const FrameText text = DescribeFrame(*frame);
    NetworkReply reply = Answer(NETWORK_SUCCESS);

    reply.length = static_cast<uint32_t>(data_.copy_in(0, byte_view(reinterpret_cast<const uint8_t *>(text.data()), text.size())));

    return reply;
}

NetworkReply SocketService::ListCounters()
{
    using counter = network_stack::counter;

    NetworkReply reply = Answer(NETWORK_SUCCESS);

    for (uint32_t i = 0; i < static_cast<uint32_t>(counter::COUNT); i++)
    {
        const counter which = static_cast<counter>(i);
        const minstd::string_view name = network_stack::to_string(which);
        NetworkCounter entry = {.name = {}, .value = stack_.count(which)};

        memcpy(entry.name, name.data(), minstd::min(name.size(), sizeof(entry.name) - 1));
        AppendTo(reply, entry);
    }

    return reply;
}

NetworkReply SocketService::Configure(uint32_t interface, uint64_t data_length)
{
    if ((interface == 0) || (interface > interface_count_))
    {
        return Answer(NETWORK_NO_SUCH_INTERFACE);
    }

    NetworkConfiguration wanted;

    if (data_length != sizeof(wanted))
    {
        return Answer(NETWORK_BAD_REQUEST);
    }

    memcpy(&wanted, data_.view().data(), sizeof(wanted));

    if ((wanted.mode > NETWORK_AUTOMATIC) || ((wanted.family != NETWORK_IPV4) && (wanted.family != NETWORK_IPV6)))
    {
        return Answer(NETWORK_BAD_REQUEST);
    }

    Interface &found = *interfaces_[interface - 1];
    minstd::optional<NetworkConfiguration> &told = found.told_[(wanted.family == NETWORK_IPV4) ? 0 : 1];
    bool &resumed = found.resumed_[(wanted.family == NETWORK_IPV4) ? 0 : 1];

    //  The kernel tells each new service what the last one knew.  Doing it again would lose the address, and the connections with it.

    const bool done = resumed && told && minstd::equal_bytes(ViewOf(*told), ViewOf(wanted));

    resumed = false;

    if (done)
    {
        return Answer(NETWORK_SUCCESS);
    }

    const int32_t result = (wanted.family == NETWORK_IPV4) ? ConfigureIpv4(found.attached_, wanted) : ConfigureIpv6(found.attached_, wanted);

    if (result == NETWORK_SUCCESS)
    {
        told = wanted;
    }

    return Answer(result);
}

NetworkReply SocketService::Connect(uint32_t client, const NetworkRequest &request)
{
    const GroupResult group = Group(request.interface);
    const minstd::optional<ip_address> host = AddressFrom(request.address);

    if (!group || !host)
    {
        return Answer(group ? NETWORK_BAD_REQUEST : NETWORK_NO_SUCH_INTERFACE);
    }

    if (!MayOpen(client, Kind::CONNECTION))
    {
        return Answer(NETWORK_NO_ROOM);
    }

    network_stack::connect_tcp_result opened = group->connect_tcp({.ip_address_ = *host, .port_ = tcp_port(static_cast<uint16_t>(request.address.port))},
                                                                  {.no_delay_ = (request.flags & NETWORK_FLAG_NO_DELAY) != 0});

    if (!opened)
    {
        return Answer(ResultOf(opened.result_code()));
    }

    Socket socket;

    socket.kind_ = Kind::CONNECTION;
    socket.connection_.emplace(minstd::move(*opened));

    return Added(client, minstd::move(socket));
}

NetworkReply SocketService::Listen(uint32_t client, const NetworkRequest &request)
{
    const GroupResult group = Group(request.interface);

    if (!group)
    {
        return Answer(NETWORK_NO_SUCH_INTERFACE);
    }

    if (!MayOpen(client, Kind::LISTENER))
    {
        return Answer(NETWORK_NO_ROOM);
    }

    network_stack::listen_tcp_result opened = group->listen_tcp(tcp_port(static_cast<uint16_t>(request.address.port)),
                                                                {.no_delay_ = (request.flags & NETWORK_FLAG_NO_DELAY) != 0});

    if (!opened)
    {
        return Answer(ResultOf(opened.result_code()));
    }

    Socket socket;

    socket.kind_ = Kind::LISTENER;
    socket.listener_.emplace(minstd::move(*opened));
    socket.opened_by_ = request;

    return Added(client, minstd::move(socket));
}

//  With no room for it, the connection stays the listener's.

NetworkReply SocketService::Accept(uint32_t client, const ClientScopes &scopes, uint64_t handle)
{
    SocketTable::find_result found = sockets_.Find(client, handle);

    if (!found || !(*found).listener_)
    {
        return Answer((found.result_code() == handle_result_code::STALE_HANDLE) ? NETWORK_STALE_HANDLE : NETWORK_BAD_HANDLE);
    }

    const int32_t checked = CheckNetworkUse(scopes, {.operation_ = NETWORK_ACCEPT, .port_ = (*found).opened_by_.address.port,
                                                     .connections_ = CountOf(client, Kind::CONNECTION) + 1});

    if (checked != NETWORK_SUCCESS)
    {
        return Answer(checked);
    }

    if (!MayOpen(client, Kind::CONNECTION) || !sockets_.HasRoomFor(client))
    {
        return Answer(NETWORK_NO_ROOM);
    }

    minimaltcpip::tcp_listener::accept_result accepted = (*found).listener_->accept();

    if (!accepted)
    {
        return Answer((accepted.result_code() == network_stack::accept_tcp_result_code::EMPTY) ? NETWORK_WOULD_BLOCK : NETWORK_CLOSED);
    }

    const minimaltcpip::tcp_status status = accepted->status();
    Socket socket;

    socket.kind_ = Kind::CONNECTION;
    socket.connection_.emplace(minstd::move(*accepted));

    NetworkReply reply = Added(client, minstd::move(socket));

    reply.address = AddressOf(status.endpoints_.remote_.ip_address_, status.endpoints_.remote_.port_.value());

    return reply;
}

NetworkReply SocketService::Open(uint32_t client, Kind kind, const NetworkRequest &request)
{
    if (!MayOpen(client, kind))
    {
        return Answer(NETWORK_NO_ROOM);
    }

    Socket socket;

    socket.kind_ = kind;
    socket.opened_by_ = request;

    if (const int32_t result = Start(socket); result != NETWORK_SUCCESS)
    {
        return Answer(result);
    }

    const uint32_t port = socket.udp_ ? socket.opened_by_.address.port : 0;
    NetworkReply reply = Added(client, minstd::move(socket));

    reply.address.port = port;

    return reply;
}

int32_t SocketService::Start(Socket &socket)
{
    GroupResult group = Group(socket.opened_by_.interface);

    if (!group)
    {
        return NETWORK_NO_SUCH_INTERFACE;
    }

    return (socket.kind_ == Kind::UDP) ? StartUdp(socket, *group) : (socket.kind_ == Kind::LOOKUP) ? StartLookup(socket, *group) : StartPing(socket, *group);
}

int32_t SocketService::StartUdp(Socket &socket, minimaltcpip::interface_group &group)
{
    using Code = network_stack::open_udp_result_code;

    network_stack::open_udp_result opened = group.open_udp(udp_port(static_cast<uint16_t>(socket.opened_by_.address.port)));

    if (!opened)
    {
        return (opened.result_code() == Code::PORT_IN_USE) ? NETWORK_PORT_IN_USE : NETWORK_NO_ROOM;
    }

    socket.opened_by_.address.port = opened->port().value();
    socket.udp_.emplace(minstd::move(*opened));

    return NETWORK_SUCCESS;
}

int32_t SocketService::StartLookup(Socket &socket, minimaltcpip::interface_group &group)
{
    network_stack::start_lookup_result started = group.start_lookup(minstd::string_view(socket.opened_by_.name, socket.opened_by_.name_length));

    if (!started)
    {
        return NETWORK_NO_ROOM;
    }

    socket.lookup_.emplace(minstd::move(*started));

    return NETWORK_SUCCESS;
}

int32_t SocketService::StartPing(Socket &socket, minimaltcpip::interface_group &group)
{
    const NetworkRequest &request = socket.opened_by_;
    const minstd::optional<ip_address> host = AddressFrom(request.address);

    if (!host || (request.sequence > UINT16_MAX))
    {
        return NETWORK_BAD_REQUEST;
    }

    if (request.length > NETWORK_PING_MAX)
    {
        return NETWORK_TOO_LONG;
    }

    network_stack::start_echo_result started = group.start_echo(*host, {.sequence_ = static_cast<uint16_t>(request.sequence), .payload_length_ = request.length},
                                                                minimaltcpip::milliseconds(request.timeout_ms));

    if (!started)
    {
        return ResultOf(started.result_code());
    }

    socket.echo_.emplace(minstd::move(*started));

    return NETWORK_SUCCESS;
}

NetworkReply SocketService::Send(Socket &socket, const NetworkRequest &request, uint64_t data_length)
{
    const byte_view bytes = data_.view().first(data_length);
    NetworkReply reply = Answer(NETWORK_SUCCESS);

    if (socket.udp_)
    {
        const minstd::optional<ip_address> host = AddressFrom(request.address);

        if (!host)
        {
            return Answer(NETWORK_BAD_REQUEST);
        }

        reply.result = ResultOf(
            socket.udp_->send({.ip_address_ = *host, .port_ = udp_port(static_cast<uint16_t>(request.address.port))}, bytes).result_code());
        reply.size = (reply.result == NETWORK_SUCCESS) ? data_length : 0;

        return reply;
    }

    if (!socket.connection_)
    {
        return Answer(NETWORK_BAD_HANDLE);
    }

    const tcp_connection::send_result sent = socket.connection_->send(bytes);

    if (sent)
    {
        reply.size = *sent;
        return reply;
    }

    if (sent.result_code() == tcp_connection_result_code::FULL)
    {
        return Answer(NETWORK_WOULD_BLOCK);
    }

    const int32_t ended = ResultOf(socket.connection_->progress().ending_);

    return Answer((ended == NETWORK_SUCCESS) ? NETWORK_CLOSED : ended);
}

NetworkReply SocketService::Receive(Socket &socket, uint32_t length)
{
    if (length == 0)
    {
        return Answer(NETWORK_BAD_REQUEST);
    }

    if (socket.connection_)
    {
        return ReceiveStream(socket, length);
    }

    return socket.udp_ ? ReceiveDatagram(socket, length) : Answer(NETWORK_BAD_HANDLE);
}

NetworkReply SocketService::ReceiveStream(Socket &socket, uint32_t length)
{
    NetworkReply reply = Answer(NETWORK_SUCCESS);

    while (reply.length < length)
    {
        const tcp_connection::receive_result received = socket.connection_->receive(length - reply.length);

        if (!received)
        {
            if (reply.length > 0)
            {
                break;
            }

            if (received.result_code() == tcp_connection_result_code::EMPTY)
            {
                return Answer(NETWORK_WOULD_BLOCK);
            }

            return Answer((received.result_code() == tcp_connection_result_code::END) ? NETWORK_ENDED
                                                                                     : ResultOf(socket.connection_->progress().ending_));
        }

        reply.length += static_cast<uint32_t>(data_.copy_in(reply.length, *received));
    }

    reply.size = reply.length;

    return reply;
}

NetworkReply SocketService::ReceiveDatagram(Socket &socket, uint32_t length)
{
    const udp_socket::receive_result received = socket.udp_->receive();

    if (received)
    {
        const minimaltcpip::received_datagram &datagram = *received;
        const byte_view payload = datagram.payload_.view();
        NetworkReply reply = Answer(NETWORK_SUCCESS);

        reply.length = static_cast<uint32_t>(data_.copy_in(0, payload.first(length)));
        reply.size = payload.length();
        reply.address = AddressOf(datagram.source_.ip_address_, datagram.source_.port_.value());

        return reply;
    }

    const udp_socket::error_result error = socket.udp_->take_error();

    if (!error)
    {
        return Answer(NETWORK_WOULD_BLOCK);
    }

    NetworkReply reply = Answer(error->path_mtu_ ? NETWORK_TOO_LONG : NETWORK_UNREACHABLE);

    reply.address = AddressOf(error->destination_.ip_address_, error->destination_.port_.value());

    return reply;
}

NetworkReply SocketService::State(const Socket &socket)
{
    if (socket.connection_)
    {
        const minimaltcpip::tcp_status status = socket.connection_->status();
        const bool connecting = (status.state_ == tcp_state::SYN_SENT) || (status.state_ == tcp_state::SYN_RECEIVED);
        NetworkReply reply = Answer(connecting ? NETWORK_WOULD_BLOCK : ResultOf(status.ending_));

        reply.address = AddressOf(status.endpoints_.remote_.ip_address_, status.endpoints_.remote_.port_.value());

        return reply;
    }

    if (socket.lookup_)
    {
        const minimaltcpip::lookup_status status = socket.lookup_->status();
        NetworkReply reply = Answer(ResultOf(status.state_));

        reply.size = status.cached_ ? 0 : status.queries_;

        for (const ip_address &found : status.addresses_)
        {
            AppendTo(reply, AddressOf(found, 0));
        }

        return reply;
    }

    if (socket.echo_)
    {
        const minimaltcpip::echo_status status = socket.echo_->status();
        NetworkReply reply = Answer(ResultOf(status.state_));

        reply.address = AddressOf(status.responder_, 0);
        reply.size = (static_cast<uint64_t>(status.error_type_) << 8) | status.error_code_;

        return reply;
    }

    return Answer(NETWORK_SUCCESS);
}

NetworkReply SocketService::ListEvents(uint32_t client)
{
    static_assert(MAX_HANDLES * sizeof(NetworkEvent) <= NETWORK_DATA_SIZE);

    NetworkReply reply = Answer(NETWORK_SUCCESS);

    sockets_.ForEach([&](uint32_t owner, uint64_t handle, Socket &socket)
                     {
                         if ((owner == client) && (socket.events_ != 0))
                         {
                             const NetworkEvent event = {.handle = handle, .events = socket.events_, .reserved = 0};

                             AppendTo(reply, event);
                             socket.events_ = 0;
                         }
                     });

    return reply;
}
