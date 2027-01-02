// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <atomic>
#include <memory>
#include <optional>

#include "task/basic_wait_queue.h"
#include "task/channel_scopes.h"
#include "task/tasks.h"
#include "uapi/channels.h"

namespace task
{
    //  One call on a channel: a message each way, and optionally bulk data each way through the channel's data area.
    //      The call sets reply_length and data_in_length.  A process's call has its user addresses here.

    struct ChannelCall
    {
        const void *request = nullptr;
        size_t request_length = 0;

        void *reply = nullptr;
        size_t reply_capacity = 0;

        const void *data_out = nullptr;         //  to the driver, at most the channel's data size
        size_t data_out_length = 0;

        void *data_in = nullptr;                //  from the driver
        size_t data_in_capacity = 0;

        size_t reply_length = 0;
        size_t data_in_length = 0;
    };

    //  A request as its driver receives it, or the client that exited.

    struct ChannelReceipt
    {
        size_t data_length_ = 0;
        uint32_t client_ = CHANNEL_KERNEL_CLIENT;
    };

    template <typename Policy>
    class BasicChannel;

    //  Where a channel tells a client that there is something to look at.  Called under the channel's lock with IRQs off, so
    //      it may wake tasks but not call that channel.

    class ChannelEventSink
    {
    public:
        virtual void Raise(uint64_t events) = 0;

    protected:
        ~ChannelEventSink() = default;
    };

    //  A process's right to call one channel.  Its task owns it, and gives it back to the channel when it exits, so
    //      telling the driver needs no memory then.  Once connected (BasicChannel::Connect()) it is told of the channel's
    //      events through 'sink', which must outlive it.

    class ChannelConnection
    {
    public:
        //  What 'scopes' refers to must stay until the channel has been told Disconnect().

        explicit ChannelConnection(uint32_t process_id, const ChannelScopes &scopes = {})
            : process_id_(process_id),
              scopes_(scopes)
        {
        }

        ChannelConnection(uint32_t process_id, ChannelEventSink &sink, uint64_t event, const ChannelScopes &scopes = {})
            : process_id_(process_id),
              sink_(&sink),
              event_(event),
              scopes_(scopes)
        {
        }

        //  A loop, so that freeing a long list doesn't recurse down the kernel stack.

        ~ChannelConnection()
        {
            while (next_exited_)
            {
                next_exited_ = minstd::move(next_exited_->next_exited_);
            }
        }

        ChannelConnection(const ChannelConnection &) = delete;
        ChannelConnection &operator=(const ChannelConnection &) = delete;

        uint32_t ProcessId() const
        {
            return process_id_;
        }

        //  Only for the task that owns it: whether its last call found the driver hung.

        void SetServerHung(bool hung)
        {
            server_hung_ = hung;
        }

        bool ServerHung() const
        {
            return server_hung_;
        }

    private:
        template <typename Policy>
        friend class BasicChannel;

        void RaiseEvent()
        {
            if (sink_ != nullptr)
            {
                sink_->Raise(event_);
            }
        }

        const uint32_t process_id_;
        ChannelEventSink *const sink_ = nullptr;
        const uint64_t event_ = 0;
        const ChannelScopes scopes_;
        bool server_hung_ = false;
        minstd::unique_ptr<ChannelConnection> next_exited_;

        //  The channel's list of the connected, under its lock.

        bool connected_ = false;

        //  Whether that server understands the scopes: also under the channel's lock.

        mutable uint32_t compared_with_ = 0;
        mutable bool understood_ = false;

        ChannelConnection *next_connected_ = nullptr;
        ChannelConnection *previous_connected_ = nullptr;
    };

    //  Callers' requests to the driver process serving the channel, one at a time, and its replies.  Both travel
    //      in memory shared with the driver (uapi/channels.h): a control page for the messages, then a data area for
    //      bulk data.  The kernel's view of it is set with SetMemory().
    //
    //      channel.Call(&request, sizeof(request), &reply, sizeof(reply), reply_length, milliseconds(100));    //  kernel
    //      int length = channel.Receive(data_length);  ...  channel.Reply(reply_length, reply_data_length);    //  driver
    //
    //  The driver can't hang a caller: a call fails at its timeout, or as soon as the driver exits (Unbind()).  A
    //      request the driver took before its caller gave up still holds the channel until the driver replies to it,
    //      and that reply is dropped.  Callers wait their turn, each within its own timeout.  A new
    //      caller may take a channel just freed ahead of them.  When a waiting caller loses its turn that way, the next goes
    //      to the head of the queue, as with BasicMutex, so none starves.
    //
    //  A process calls with CallAs() and its connection.  Its waits end if it is killed.  Disconnect() tells the driver
    //      that it is gone, after its last request.  A connection outlives the driver, so a restarted driver may be told
    //      of a client it never heard from.
    //
    //  A connected client is told, by an event, when its driver exits, when a new one starts to receive, and when the driver
    //      calls NotifyClient().
    //
    //  To replace the driver without failing a call, CloseAdmission(): the driver finishes the request it has, its receives
    //      return CHANNEL_QUIESCE, and new callers wait, that time not counting against their timeouts.  Rebind() then gives
    //      the channel to the new driver, whose first BeginServing() lets the callers in.
    //
    //  ParkWhenServerExits() makes a driver's exit close admission too, for a driver that is about to be restarted: the
    //      call it held fails, and the rest wait for its successor.  ServerExiting() does so ahead of Unbind(), which
    //      comes only once the process has been released.
    //
    //  A client whose scopes have an attribute that the present driver doesn't understand gets CHANNEL_NOT_PERMITTED.  That is looked
    //      at as its request becomes the driver's, which can't change after that without failing the call, so no swap comes between.
    //
    //  The driver may write its memory at any time, so a reply and its data are untrusted.  Receive() and Reply() are
    //      for the channel's driver alone: the system calls check that the caller serves the channel.  Policy is as for
    //      BasicWaitQueue.

    template <typename Policy>
    class BasicChannel
    {
    private:
        typedef enum class State : uint32_t
        {
            IDLE = 0,
            CLAIMED,        //  a caller is copying its request into the shared memory
            REQUESTED,
            SERVING,        //  the driver has the request
            ABANDONED,      //  the driver has the request, but its caller gave up
            REPLIED,
            FAILED,         //  the driver exited holding the request
            HANDED_OFF,     //  free, but only for next_caller_
        } State;

        static constexpr uint32_t NO_SERVER = 0;        //  process ids start at 1

        //  The channel's lock, with IRQs off: a waker never runs under it.

        class Locked
        {
        public:
            explicit Locked(typename Policy::Lock &lock)
                : lock_(lock)
            {
                lock_.Lock();
            }

            ~Locked()
            {
                lock_.Unlock();
            }

            Locked(const Locked &) = delete;
            Locked &operator=(const Locked &) = delete;

        private:
            typename Policy::IRQGuard irqs_;
            typename Policy::Lock &lock_;
        };

        using WaitQueue = BasicWaitQueue<Policy>;
        using ConnectionPointer = minstd::unique_ptr<ChannelConnection>;

        struct KernelMemory
        {
            static bool CopyFromCaller(void *to, const void *from, size_t length)
            {
                memcpy(to, from, length);
                return true;
            }

            static bool CopyToCaller(void *to, const void *from, size_t length)
            {
                memcpy(to, from, length);
                return true;
            }
        };

    public:
        BasicChannel() = default;

        BasicChannel(const BasicChannel &) = delete;
        BasicChannel(BasicChannel &&) = delete;

        BasicChannel &operator=(const BasicChannel &) = delete;
        BasicChannel &operator=(BasicChannel &&) = delete;

        //  CHANNEL_DATA_OFFSET + data_size bytes, kept for the channel's lifetime.  Before any Bind().

        void SetMemory(uint8_t *memory, size_t data_size)
        {
            memory_ = memory;
            data_size_ = data_size;
        }

        uint8_t *Memory() const
        {
            return memory_;
        }

        size_t DataSize() const
        {
            return data_size_;
        }

        //  The process serving the channel, or 0.

        uint32_t Server() const
        {
            return server_.load(minstd::memory_order_acquire);
        }

        //  False if another process serves the channel; true, too, if 'server' already does.

        //      'understands' lists the attributes it enforces, and must stay until Unbind().

        bool Bind(uint32_t server, minstd::string_view understands = {})
        {
            if ((server == NO_SERVER) || (memory_ == nullptr))
            {
                return false;
            }

            Locked locked(lock_);

            const uint32_t current = server_.load(minstd::memory_order_relaxed);

            if (current == NO_SERVER)
            {
                server_.store(server, minstd::memory_order_release);
                understands_ = understands;
                new_server_ = true;
                announce_server_.store(true, minstd::memory_order_release);
                return true;
            }

            return current == server;
        }

        //  Ends the driver's receive with CHANNEL_EVENT, or its next one if it isn't waiting.  Events merge until a
        //      receive returns one, so the driver checks every source of them each time.  Any context, ISRs included.

        void Signal()
        {
            if (!event_.exchange(true, minstd::memory_order_acq_rel))
            {
                driver_queue_.WakeAll();
            }
        }

        //  From now on callers wait instead of being let in, or refused for want of a driver.  Their timeouts stand still
        //      until OpenAdmission(), or until 'until_ticks' if that is sooner.  They may wait longer than that, so whoever
        //      closes admission must see that it opens.

        void CloseAdmission(uint64_t until_ticks)
        {
            {
                Locked locked(lock_);

                Close(until_ticks);
            }

            driver_queue_.WakeAll();
        }

        //  The same, but nothing if a driver serves the channel already.

        void CloseAdmissionUntilServed(uint64_t until_ticks)
        {
            Locked locked(lock_);

            if (Server() == NO_SERVER)
            {
                Close(until_ticks);
            }
        }

        //  Until this is called again, a driver's exit closes admission for 'limit'.  With 0, the default, it doesn't.

        void ParkWhenServerExits(microseconds limit)
        {
            Locked locked(lock_);

            park_on_exit_ = limit;
        }

        //  Nothing if 'server' doesn't serve the channel, or its exit isn't to park callers.

        void ServerExiting(uint32_t server)
        {
            Locked locked(lock_);

            if ((server != NO_SERVER) && (Server() == server))
            {
                ParkForExit();
            }
        }

        void OpenAdmission()
        {
            {
                Locked locked(lock_);

                if (!AdmissionClosed())
                {
                    return;
                }

                parked_ticks_ = ParkedTicksBy(Policy::NowTicks());
                admission_closed_.store(false, minstd::memory_order_release);
            }

            claim_queue_.WakeAll();
            driver_queue_.WakeAll();
        }

        bool AdmissionClosed() const
        {
            return admission_closed_.load(minstd::memory_order_acquire);
        }

        //  For the driver, before each receive.  True if that let the callers in: admission was closed, and the driver is
        //      new since then.

        bool BeginServing()
        {
            if (announce_server_.load(minstd::memory_order_acquire))
            {
                {
                    Locked locked(lock_);

                    announce_server_.store(false, minstd::memory_order_relaxed);
                    NotifyConnected();
                }

                Policy::PreemptionPoint();
            }

            if (!AdmissionClosed())
            {
                return false;
            }

            {
                Locked locked(lock_);

                if (!new_server_)
                {
                    return false;
                }
            }

            OpenAdmission();

            return true;
        }

        //  For the driver, with admission closed: waits until the last caller has its reply, so that nothing is in flight.
        //      CHANNEL_SUCCESS, or CHANNEL_REPLY_PENDING, CHANNEL_INTERRUPTED, or CHANNEL_NOT_SERVING if admission is open.

        int AwaitIdle()
        {
            for (;;)
            {
                const auto outcome = driver_queue_.WaitOnce([this]()
                                                            {
                                                                const State state = GetState();
                                                                return !AdmissionClosed() || (state == State::IDLE) || (state == State::SERVING) ||
                                                                       (state == State::ABANDONED);
                                                            },
                                                            WaitReason::CHANNEL, 0, WaitQueue::Position::TAIL);

                if (outcome == WaitQueue::Outcome::INTERRUPTED)
                {
                    return CHANNEL_INTERRUPTED;
                }

                Locked locked(lock_);

                if (!AdmissionClosed())
                {
                    return CHANNEL_NOT_SERVING;
                }

                switch (GetState())
                {
                case State::IDLE:
                    return CHANNEL_SUCCESS;

                case State::SERVING:
                case State::ABANDONED:
                    return CHANNEL_REPLY_PENDING;

                default:
                    break;
                }
            }
        }

        //  Gives the channel to another driver, with its pending events and the clients whose exits are yet to be told.
        //      False unless 'from' serves it, admission is closed and nothing is in flight.

        bool Rebind(uint32_t from, uint32_t to, minstd::string_view understands = {})
        {
            Locked locked(lock_);

            if ((from == NO_SERVER) || (to == NO_SERVER) || (Server() != from) || !AdmissionClosed() || (GetState() != State::IDLE))
            {
                return false;
            }

            server_.store(to, minstd::memory_order_release);
            understands_ = understands;
            new_server_ = true;
            announce_server_.store(true, minstd::memory_order_release);

            return true;
        }

        //  Fails the call whose request the driver holds.  Nothing if 'server' doesn't serve the channel.

        void Unbind(uint32_t server)
        {
            ConnectionPointer exited_clients;       //  freed after the lock is let go

            {
                Locked locked(lock_);

                if ((server == NO_SERVER) || (server_.load(minstd::memory_order_relaxed) != server))
                {
                    return;
                }

                ParkForExit();
                server_.store(NO_SERVER, minstd::memory_order_release);
                understands_ = {};
                event_.store(false, minstd::memory_order_relaxed);

                exited_clients = TakeExitedClients();
                NotifyConnected();

                switch (GetState())
                {
                case State::REQUESTED:
                case State::SERVING:
                    SetState(State::FAILED);
                    break;

                case State::ABANDONED:
                    SetState(State::IDLE);
                    break;

                default:
                    break;
                }
            }

            reply_queue_.WakeAll();
            claim_queue_.WakeAll();
        }

        //  From now on 'client' is told of the channel's events, until Disconnect().

        void Connect(ChannelConnection &client)
        {
            Locked locked(lock_);

            if (client.connected_)
            {
                return;
            }

            client.connected_ = true;
            client.previous_connected_ = nullptr;
            client.next_connected_ = connected_;

            if (connected_ != nullptr)
            {
                connected_->previous_connected_ = &client;
            }

            connected_ = &client;
        }

        //  An event for one client, from the driver.  False if no such process is connected.

        bool NotifyClient(uint32_t process_id)
        {
            bool found = false;

            {
                Locked locked(lock_);

                for (ChannelConnection *client = connected_; !found && (client != nullptr); client = client->next_connected_)
                {
                    if (client->process_id_ == process_id)
                    {
                        client->RaiseEvent();
                        found = true;
                    }
                }
            }

            Policy::PreemptionPoint();

            return found;
        }

        //  For the driver: the scopes of a client, as sc_ChannelClientGrant() gives them.  CHANNEL_FROM_KERNEL goes by who made the call
        //      that the driver holds, not by the client's id alone.

        int ScopesOf(uint32_t process_id, minstd::byte_region to, size_t &length)
        {
            Locked locked(lock_);

            length = 0;

            if (process_id == CHANNEL_KERNEL_CLIENT)
            {
                const State state = GetState();
                const bool held = (state == State::SERVING) || (state == State::ABANDONED);

                return (held && request_from_kernel_) ? CHANNEL_FROM_KERNEL : CHANNEL_NO_CLIENT;
            }

            for (const ChannelConnection *client = connected_; client != nullptr; client = client->next_connected_)
            {
                if (client->process_id_ == process_id)
                {
                    length = client->scopes_.CopyTo(to);

                    return (length <= to.length()) ? CHANNEL_SUCCESS : CHANNEL_TOO_LONG;
                }
            }

            return CHANNEL_NO_CLIENT;
        }

        //  Once the client can make no more calls.  Its driver, if the channel has one, is told.

        void Disconnect(ConnectionPointer client)
        {
            {
                Locked locked(lock_);

                if (!client)
                {
                    return;
                }

                RemoveConnected(*client);

                if (Server() == NO_SERVER)
                {
                    return;
                }

                client->next_exited_ = minstd::move(exited_clients_);
                exited_clients_ = minstd::move(client);
                client_exited_.store(true, minstd::memory_order_release);
            }

            driver_queue_.WakeAll();
        }

        //  CHANNEL_SUCCESS, or CHANNEL_NO_SERVER, CHANNEL_SERVER_EXITED, CHANNEL_TIMED_OUT or CHANNEL_TOO_LONG: the request
        //      or its data, which the driver then never saw, or the reply or its data, of which nothing is copied.

        int Call(ChannelCall &call, microseconds timeout)
        {
            return CallWith<KernelMemory>(minstd::nullopt, call, Policy::DeadlineAfter(timeout), WaitReason::IO);
        }

        //  A process's call: as above, or CHANNEL_NOT_PERMITTED, CHANNEL_INTERRUPTED if it is being killed, or CHANNEL_BAD_ADDRESS.  Memory copies
        //      from and to the process, and fails rather than faults on an address that isn't its own.  deadline_ticks is
        //      0 for none.

        template <typename Memory>
        int CallAs(const ChannelConnection &client, ChannelCall &call, uint64_t deadline_ticks)
        {
            return CallWith<Memory>(minstd::reference_wrapper<const ChannelConnection>(client), call, deadline_ticks, WaitReason::CHANNEL);
        }

        //  A call with messages only.

        int Call(const void *request, size_t request_length, void *reply, size_t reply_capacity, size_t &reply_length, microseconds timeout)
        {
            ChannelCall call;

            call.request = request;
            call.request_length = request_length;
            call.reply = reply;
            call.reply_capacity = reply_capacity;

            const int result = Call(call, timeout);

            reply_length = call.reply_length;

            return result;
        }

        //  For the driver.  The request's length, with the length of the data it carries in data_length, or
        //      CHANNEL_EVENT, CHANNEL_QUIESCE, CHANNEL_TIMED_OUT or CHANNEL_REPLY_PENDING.

        int Receive(microseconds timeout, size_t &data_length)
        {
            return ReceiveUntil(Policy::DeadlineAfter(timeout), data_length);
        }

        int Receive(microseconds timeout)
        {
            size_t data_length = 0;

            return ReceiveUntil(Policy::DeadlineAfter(timeout), data_length);
        }

        //  deadline_ticks is 0 for none.

        int ReceiveUntil(uint64_t deadline_ticks, size_t &data_length)
        {
            ChannelReceipt receipt;

            const int result = ReceiveNext(deadline_ticks, receipt, false);

            data_length = receipt.data_length_;

            return result;
        }

        //  For a driver with clients: also who sent the request, and CHANNEL_CLIENT_EXITED for each client that is gone.
        //      The receives above drop those.

        int ReceiveFrom(uint64_t deadline_ticks, ChannelReceipt &receipt)
        {
            return ReceiveNext(deadline_ticks, receipt, true);
        }

        //  For the driver: the reply is in the control page and its data at the start of the data area.
        //      CHANNEL_ABANDONED when its caller gave up, and CHANNEL_TOO_LONG when it has less room, which it is told too.
        //      Either way the request is answered, so a driver that ignores the result can receive the next.

        int Reply(size_t length, size_t data_length = 0)
        {
            bool abandoned = false;
            bool fits = false;

            {
                Locked locked(lock_);

                switch (GetState())
                {
                case State::SERVING:
                    fits = (length <= reply_capacity_) && (data_length <= data_in_capacity_);
                    reply_fits_ = fits;
                    reply_length_ = fits ? length : 0;
                    reply_data_length_ = fits ? data_length : 0;
                    SetState(State::REPLIED);
                    break;

                case State::ABANDONED:
                    abandoned = true;
                    break;

                default:
                    return CHANNEL_NOT_SERVING;
                }
            }

            if (abandoned)
            {
                FreeChannel();
                return CHANNEL_ABANDONED;
            }

            reply_queue_.WakeAll();

            return fits ? CHANNEL_SUCCESS : CHANNEL_TOO_LONG;
        }

    private:
        uint8_t *memory_ = nullptr;
        size_t data_size_ = 0;

        typename Policy::Lock lock_;

        minstd::atomic<uint32_t> state_{static_cast<uint32_t>(State::IDLE)};
        minstd::atomic<uint32_t> server_{NO_SERVER};
        minstd::atomic<bool> event_{false};
        minstd::atomic<bool> client_exited_{false};         //  exited_clients_ isn't empty; written under lock_
        minstd::atomic<bool> admission_closed_{false};      //  written under lock_

        minstd::atomic<bool> announce_server_{false};       //  its clients have yet to hear of the new driver; written under lock_

        ConnectionPointer exited_clients_;                  //  the driver has yet to be told; under lock_
        ChannelConnection *connected_ = nullptr;            //  under lock_

        //  Under lock_.

        minstd::string_view understands_;   //  by the server
        bool new_server_ = false;           //  bound since admission closed
        uint64_t closed_at_ = 0;
        uint64_t closed_until_ = 0;
        uint64_t parked_ticks_ = 0;         //  how long callers' timeouts have stood still, up to the last opening
        microseconds park_on_exit_{0};
        bool handoff_wanted_ = false;       //  a waiting caller lost its turn to another

        minstd::atomic<typename Policy::Task *> next_caller_{nullptr};      //  while HANDED_OFF; written under the claim queue's lock

        //  Under lock_, for the call in flight.

        uint32_t request_client_ = CHANNEL_KERNEL_CLIENT;
        bool request_from_kernel_ = false;
        size_t request_length_ = 0;
        size_t request_data_length_ = 0;
        size_t reply_capacity_ = 0;
        size_t data_in_capacity_ = 0;
        size_t reply_length_ = 0;
        bool reply_fits_ = false;
        size_t reply_data_length_ = 0;

        WaitQueue claim_queue_;         //  callers waiting their turn
        WaitQueue reply_queue_;         //  the caller in flight
        WaitQueue driver_queue_;        //  the driver, for a request

        State GetState() const
        {
            return static_cast<State>(state_.load(minstd::memory_order_acquire));
        }

        void SetState(State state)
        {
            state_.store(static_cast<uint32_t>(state), minstd::memory_order_release);
        }

        //  Under lock_.

        void NotifyConnected()
        {
            for (ChannelConnection *client = connected_; client != nullptr; client = client->next_connected_)
            {
                client->RaiseEvent();
            }
        }

        //  Under lock_.

        void RemoveConnected(ChannelConnection &client)
        {
            if (!client.connected_)
            {
                return;
            }

            if (client.previous_connected_ != nullptr)
            {
                client.previous_connected_->next_connected_ = client.next_connected_;
            }
            else
            {
                connected_ = client.next_connected_;
            }

            if (client.next_connected_ != nullptr)
            {
                client.next_connected_->previous_connected_ = client.previous_connected_;
            }

            client.connected_ = false;
        }

        //  Under lock_.

        void ParkForExit()
        {
            if (park_on_exit_.count() > 0)
            {
                Close(Policy::DeadlineAfter(park_on_exit_));
            }
        }

        //  Under lock_.

        void Close(uint64_t until_ticks)
        {
            if (AdmissionClosed())
            {
                return;
            }

            closed_at_ = Policy::NowTicks();
            closed_until_ = (until_ticks > closed_at_) ? until_ticks : closed_at_;
            new_server_ = false;
            admission_closed_.store(true, minstd::memory_order_release);
        }

        //  Under lock_.  How long callers' timeouts have stood still, by 'ticks'.

        uint64_t ParkedTicksBy(uint64_t ticks) const
        {
            return AdmissionClosed() ? parked_ticks_ + (((ticks < closed_until_) ? ticks : closed_until_) - closed_at_) : parked_ticks_;
        }

        //  Under lock_.  deadline_ticks, moved by the time parked since 'arrival', which while admission is closed runs to
        //      closed_until_.

        uint64_t ExtendedDeadline(uint64_t deadline_ticks, uint64_t arrival) const
        {
            const uint64_t parked = ParkedTicksBy(UINT64_MAX) - arrival;

            return ((deadline_ticks == 0) || (deadline_ticks > UINT64_MAX - parked)) ? deadline_ticks : deadline_ticks + parked;
        }

        //  Under lock_, with a server.  Compared once for each server that a client calls.

        bool ServerUnderstands(const ChannelConnection &client) const
        {
            const uint32_t server = Server();

            if (client.compared_with_ != server)
            {
                client.understood_ = client.scopes_.UnderstoodBy(understands_);
                client.compared_with_ = server;
            }

            return client.understood_;
        }

        //  Without a client, the kernel's.

        template <typename Memory>
        int CallWith(minstd::optional<minstd::reference_wrapper<const ChannelConnection>> client, ChannelCall &call, uint64_t deadline_ticks, WaitReason reason)
        {
            call.reply_length = 0;
            call.data_in_length = 0;

            if ((call.request_length > CHANNEL_MESSAGE_MAX) || (call.data_out_length > data_size_))
            {
                return CHANNEL_TOO_LONG;
            }

            for (bool requested = false; !requested;)
            {
                const int claimed = Claim(deadline_ticks, reason);

                if (claimed != CHANNEL_SUCCESS)
                {
                    return claimed;
                }

                //  CLAIMED keeps every other caller out, and the driver from being given the request.

                if (!Memory::CopyFromCaller(memory_ + CHANNEL_REQUEST_OFFSET, call.request, call.request_length) ||
                    !Memory::CopyFromCaller(memory_ + CHANNEL_DATA_OFFSET, call.data_out, call.data_out_length))
                {
                    FreeChannel();
                    return CHANNEL_BAD_ADDRESS;
                }

                bool permitted = true;

                {
                    Locked locked(lock_);

                    const bool served = (Server() != NO_SERVER);

                    permitted = !served || !client || ServerUnderstands(client->get());
                    requested = served && permitted;

                    if (requested)
                    {
                        request_client_ = client ? client->get().process_id_ : CHANNEL_KERNEL_CLIENT;
                        request_from_kernel_ = !client;
                        request_length_ = call.request_length;
                        request_data_length_ = call.data_out_length;
                        reply_capacity_ = (call.reply_capacity < CHANNEL_MESSAGE_MAX) ? call.reply_capacity : CHANNEL_MESSAGE_MAX;
                        data_in_capacity_ = (call.data_in_capacity < data_size_) ? call.data_in_capacity : data_size_;
                        SetState(State::REQUESTED);
                    }
                    else if (permitted)
                    {
                        SetState(State::IDLE);
                    }
                }

                if (!permitted)
                {
                    FreeChannel();
                    return CHANNEL_NOT_PERMITTED;
                }

                //  The driver exited before it had the request, so claiming again either waits for the next or fails.

                if (!requested)
                {
                    claim_queue_.WakeAll();
                }
            }

            driver_queue_.WakeOne();

            return AwaitReply<Memory>(call, deadline_ticks, reason);
        }

        //  Moves deadline_ticks by the time the caller was parked.

        int Claim(uint64_t &deadline_ticks, WaitReason reason)
        {
            const uint64_t unparked_deadline = deadline_ticks;
            const typename Policy::Task *const self = &Policy::Current();
            uint64_t arrival = 0;
            auto position = WaitQueue::Position::TAIL;

            {
                Locked locked(lock_);

                arrival = ParkedTicksBy(Policy::NowTicks());
                deadline_ticks = ExtendedDeadline(unparked_deadline, arrival);
            }

            for (;;)
            {
                const auto outcome = claim_queue_.WaitOnce([this, self]() { return !AdmissionClosed() && ((Server() == NO_SERVER) || FreeFor(self)); },
                                                           reason, deadline_ticks, position);

                minstd::optional<int> claimed;
                bool turn_unused = false;

                {
                    Locked locked(lock_);

                    const uint64_t waited_until = deadline_ticks;

                    deadline_ticks = ExtendedDeadline(unparked_deadline, arrival);

                    if (outcome == WaitQueue::Outcome::INTERRUPTED)
                    {
                        claimed = CHANNEL_INTERRUPTED;
                    }
                    else if (!AdmissionClosed() && (Server() == NO_SERVER))
                    {
                        claimed = CHANNEL_NO_SERVER;
                    }
                    else if (!AdmissionClosed() && FreeFor(self))
                    {
                        SetState(State::CLAIMED);
                        return CHANNEL_SUCCESS;
                    }
                    else if ((outcome == WaitQueue::Outcome::TIMED_OUT) && (deadline_ticks == waited_until))
                    {
                        //  A deadline that moved while the caller waited gets another look instead.

                        claimed = (Server() == NO_SERVER) ? CHANNEL_NO_SERVER : CHANNEL_TIMED_OUT;
                    }
                    else if (!AdmissionClosed())
                    {
                        handoff_wanted_ = true;
                    }

                    turn_unused = (GetState() == State::HANDED_OFF) && FreeFor(self);
                }

                if (turn_unused)
                {
                    FreeChannel();
                }

                if (claimed)
                {
                    return *claimed;
                }

                position = WaitQueue::Position::HEAD;
            }
        }

        bool FreeFor(const typename Policy::Task *caller) const
        {
            const State state = GetState();

            return (state == State::IDLE) || ((state == State::HANDED_OFF) && (next_caller_.load(minstd::memory_order_acquire) == caller));
        }

        template <typename Memory>
        int AwaitReply(ChannelCall &call, uint64_t deadline_ticks, WaitReason reason)
        {
            for (;;)
            {
                const auto outcome = reply_queue_.WaitOnce([this]()
                                                           {
                                                               const State state = GetState();
                                                               return (state == State::REPLIED) || (state == State::FAILED);
                                                           },
                                                           reason, deadline_ticks, WaitQueue::Position::TAIL);

                const bool interrupted = (outcome == WaitQueue::Outcome::INTERRUPTED);
                const bool gave_up = interrupted || (outcome == WaitQueue::Outcome::TIMED_OUT);
                const int gave_up_result = interrupted ? CHANNEL_INTERRUPTED : CHANNEL_TIMED_OUT;

                bool withdrawn = false;
                bool replied = false;
                bool fits = false;

                {
                    Locked locked(lock_);

                    switch (GetState())
                    {
                    case State::REPLIED:
                        call.reply_length = reply_length_;
                        call.data_in_length = reply_data_length_;
                        replied = true;
                        fits = reply_fits_;
                        break;

                    case State::FAILED:
                        break;

                    case State::REQUESTED:
                        if (!gave_up)
                        {
                            continue;
                        }

                        SetState(State::CLAIMED);
                        withdrawn = true;
                        break;

                    default:
                        if (!gave_up)
                        {
                            continue;
                        }

                        SetState(State::ABANDONED);
                        return gave_up_result;
                    }
                }

                if (withdrawn)
                {
                    FreeChannel();
                    return gave_up_result;
                }

                //  REPLIED and FAILED are left only here, so the reply can't change under the copy but at the driver's
                //      own hand.

                const bool copied = replied && Memory::CopyToCaller(call.reply, memory_ + CHANNEL_REPLY_OFFSET, call.reply_length) &&
                                    Memory::CopyToCaller(call.data_in, memory_ + CHANNEL_DATA_OFFSET, call.data_in_length);

                FreeChannel();

                if (!replied)
                {
                    return CHANNEL_SERVER_EXITED;
                }

                if (!fits)
                {
                    return CHANNEL_TOO_LONG;
                }

                return copied ? CHANNEL_SUCCESS : CHANNEL_BAD_ADDRESS;
            }
        }

        //  From a state only the caller leaves.

        void FreeChannel()
        {
            bool hand_off = false;

            {
                Locked locked(lock_);

                hand_off = handoff_wanted_;
                handoff_wanted_ = false;
                next_caller_.store(nullptr, minstd::memory_order_release);
                SetState(hand_off ? State::HANDED_OFF : State::IDLE);
            }

            if (hand_off)
            {
                //  Until this names a caller nobody can claim the channel, nor change its state.

                claim_queue_.WakeOne([this](typename Policy::Task *next)
                                     {
                                         next_caller_.store(next, minstd::memory_order_release);

                                         if (next == nullptr)
                                         {
                                             SetState(State::IDLE);
                                         }
                                     });
            }
            else
            {
                claim_queue_.WakeOne();
            }

            WakeQuiescingDriver();
        }

        //  A driver waiting for the channel to go quiet.

        void WakeQuiescingDriver()
        {
            if (AdmissionClosed())
            {
                driver_queue_.WakeAll();
            }
        }

        //  The driver has seen every request it is going to get until admission opens.

        bool Quiescing() const
        {
            const State state = GetState();

            return AdmissionClosed() && ((state == State::IDLE) || (state == State::REPLIED) || (state == State::FAILED));
        }

        //  Under lock_.  Every client that has exited, for the caller to free once it has let go of the lock.

        ConnectionPointer TakeExitedClients()
        {
            client_exited_.store(false, minstd::memory_order_release);

            return minstd::move(exited_clients_);
        }

        int ReceiveNext(uint64_t deadline_ticks, ChannelReceipt &receipt, bool report_exits)
        {
            receipt = ChannelReceipt{};

            {
                const State state = GetState();

                if ((state == State::SERVING) || (state == State::ABANDONED))
                {
                    return CHANNEL_REPLY_PENDING;
                }
            }

            for (;;)
            {
                const auto outcome = driver_queue_.WaitOnce([this]()
                                                            {
                                                                return (GetState() == State::REQUESTED) || event_.load(minstd::memory_order_acquire) ||
                                                                       client_exited_.load(minstd::memory_order_acquire) || Quiescing();
                                                            },
                                                            WaitReason::CHANNEL, deadline_ticks, WaitQueue::Position::TAIL);

                ConnectionPointer gone;         //  freed after the lock is let go

                {
                    Locked locked(lock_);

                    //  Before a request, so that a busy channel can't put them off.

                    if (exited_clients_ && report_exits)
                    {
                        gone = minstd::move(exited_clients_);
                        exited_clients_ = minstd::move(gone->next_exited_);
                        client_exited_.store(static_cast<bool>(exited_clients_), minstd::memory_order_release);

                        receipt.client_ = gone->process_id_;
                        return CHANNEL_CLIENT_EXITED;
                    }

                    gone = TakeExitedClients();

                    if (GetState() == State::REQUESTED)
                    {
                        SetState(State::SERVING);
                        receipt.data_length_ = request_data_length_;
                        receipt.client_ = request_client_;
                        return static_cast<int>(request_length_);
                    }

                    //  Before an event, which is left for the driver that serves next.

                    if (Quiescing())
                    {
                        return CHANNEL_QUIESCE;
                    }
                }

                if (event_.exchange(false, minstd::memory_order_acq_rel))
                {
                    return CHANNEL_EVENT;
                }

                if (outcome == WaitQueue::Outcome::TIMED_OUT)
                {
                    return CHANNEL_TIMED_OUT;
                }

                if (outcome == WaitQueue::Outcome::INTERRUPTED)
                {
                    return CHANNEL_INTERRUPTED;
                }
            }
        }
    };
} // namespace task
