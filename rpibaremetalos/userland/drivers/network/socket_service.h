// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <array>
#include <bytes>
#include <optional>

#include <minimaltcpip.h>

#include "handle_table.h"
#include "network.h"

//  The network channel's requests, on a stack.  It makes no system calls: the caller receives, replies and notifies.  'data', of
//      NETWORK_DATA_SIZE bytes, holds what comes with a request and what goes with its reply.
//
//  The stack must outlive it, and it the interfaces it is given.

class SocketService
{
private:
    static constexpr size_t MAX_HANDLES = 32;
    static constexpr size_t MAX_HANDLES_PER_CLIENT = 24;

    enum class Kind : uint32_t
    {
        NONE = 0,
        CONNECTION,
        LISTENER,
        UDP,
        LOOKUP,
        PING,
    };

    //  The one 'kind_' names is there.

    struct Socket
    {
        Kind kind_ = Kind::NONE;
        uint32_t events_ = 0;           //  that the client hasn't been told of by NETWORK_EVENTS
        minstd::byte_view unread_;      //  of a connection: received, in its own buffer, and more than the client had room for

        minstd::optional<minimaltcpip::tcp_connection> connection_;
        minstd::optional<minimaltcpip::tcp_listener> listener_;
        minstd::optional<minimaltcpip::udp_socket> udp_;
        minstd::optional<minimaltcpip::lookup> lookup_;
        minstd::optional<minimaltcpip::echo> echo_;
    };

    struct Interface
    {
        minstd::reference_wrapper<minimaltcpip::network_interface> device_;
        minimaltcpip::attached_interface attached_;
    };

    using SocketTable = HandleTable<Socket, MAX_HANDLES, MAX_HANDLES_PER_CLIENT>;
    using GroupResult = minstd::value_result<minstd::simple_success_or_failure, minimaltcpip::interface_group>;

public:
    SocketService(minimaltcpip::network_stack &stack, uint32_t instance, minstd::byte_region data)
        : stack_(stack),
          data_(data),
          sockets_(instance)
    {
    }

    //  Attaches 'device', the next number from 1.  False if the stack takes no more.

    bool AddInterface(minimaltcpip::network_interface &device);

    //  'data_length' bytes came with the request.

    NetworkReply Serve(uint32_t client, const NetworkRequest &request, uint64_t data_length);

    void ClientExited(uint32_t client)
    {
        sockets_.RemoveAllOf(client);
    }

    //  The kernel hears of it with the next events.

    void InterfaceChanged()
    {
        interface_changed_ = true;
    }

    //  'notify(client)', once for each client that something changed for since the last call.

    template <typename Notify>
    void TakeEvents(Notify &&notify)
    {
        const uint32_t completions = stack_.completions();
        minstd::array<uint32_t, MAX_HANDLES + 1> told = {};
        size_t count = 0;

        const auto tell = [&](uint32_t client)
        {
            for (size_t i = 0; i < count; i++)
            {
                if (told[i] == client)
                {
                    return;
                }
            }

            told[count++] = client;
            notify(client);
        };

        if (completions != seen_completions_)
        {
            seen_completions_ = completions;
            CollectInterfaceEvents();

            sockets_.ForEach([&](uint32_t client, uint64_t, Socket &socket)
                             {
                                 const uint32_t events = NewEvents(socket);

                                 if (events != 0)
                                 {
                                     socket.events_ |= events;
                                     tell(client);
                                 }
                             });
        }

        if (interface_changed_)
        {
            interface_changed_ = false;
            tell(CHANNEL_KERNEL_CLIENT);
        }
    }

private:
    minimaltcpip::network_stack &stack_;
    const minstd::byte_region data_;

    minstd::array<minstd::optional<Interface>, minimaltcpip::network_stack::MAX_BINDINGS> interfaces_;
    uint32_t interface_count_ = 0;
    bool interface_changed_ = false;

    SocketTable sockets_;
    uint32_t seen_completions_ = 0;

    static uint32_t NewEvents(Socket &socket);
    void CollectInterfaceEvents();

    GroupResult Group(uint32_t interface);
    bool MayOpen(uint32_t client, Kind kind);
    NetworkReply Added(uint32_t client, Socket &&socket);

    //  A report, after those already in the reply's data; one with no room left for all of it is left out.

    template <typename Report>
    void AppendTo(NetworkReply &reply, const Report &report)
    {
        if (data_.length() - reply.length >= sizeof(report))
        {
            reply.length += static_cast<uint32_t>(data_.copy_in(reply.length, minstd::byte_view(reinterpret_cast<const uint8_t *>(&report), sizeof(report))));
        }
    }

    NetworkReply DescribeInterface(uint32_t interface);
    NetworkReply DescribeState(uint32_t client, const NetworkRequest &request);
    NetworkReply Trace(uint32_t client, const NetworkRequest &request, minimaltcpip::network_interface &device);
    NetworkReply ListCounters();
    NetworkReply Configure(uint32_t client, uint32_t interface, uint64_t data_length);
    NetworkReply Connect(uint32_t client, const NetworkRequest &request);
    NetworkReply Listen(uint32_t client, const NetworkRequest &request);
    NetworkReply Accept(uint32_t client, uint64_t handle);
    NetworkReply OpenUdp(uint32_t client, const NetworkRequest &request);
    NetworkReply Send(Socket &socket, const NetworkRequest &request, uint64_t data_length);
    NetworkReply Receive(Socket &socket, uint32_t length);
    NetworkReply ReceiveStream(Socket &socket, uint32_t length);
    NetworkReply ReceiveDatagram(Socket &socket, uint32_t length);
    NetworkReply State(const Socket &socket);
    NetworkReply StartLookup(uint32_t client, const NetworkRequest &request);
    NetworkReply StartPing(uint32_t client, const NetworkRequest &request);
    NetworkReply ListEvents(uint32_t client);
};
