// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "task/channels.h"

#include <string.h>

#include "devices/log.h"
#include "heaps.h"
#include "platform/address_space_layout.h"
#include "platform/memory_model.h"
#include "services/program_manager.h"
#include "task/append_only_list.h"
#include "task/channel_graph.h"
#include "task/channel_scopes.h"
#include "task/task_impl.h"
#include "task/user_access.h"
#include "uapi/channels.h"
#include "uapi/console.h"
#include "uapi/hw_rng.h"
#include "uapi/management.h"
#include "uapi/packet_ring.h"
#include "uapi/sd_card.h"

namespace
{
    static_assert(CHANNEL_DATA_OFFSET + CHANNEL_DATA_MAX <= USER_CHANNEL_SLOT, "a channel's memory fits its slot");

    //  The kernel's own of each channel.  Its address never changes.

    struct ChannelState
    {
        task::Channel channel_;
        task::ChannelListener *listener_ = nullptr;
        uint64_t memory_ = 0;                       //  physical; 0 if it has none
        minstd::atomic<uint32_t> ring_client_{0};   //  that has its packet rings mapped, or 0
        ChannelCalls calls_;                        //  under graph_lock
    };

    constexpr uint32_t SYSTEM_CHANNEL_COUNT = static_cast<uint32_t>(ChannelId::SYSTEM_COUNT);

    ChannelState system_states[SYSTEM_CHANNEL_COUNT];
    AppendOnlyList<ChannelState> found_states;      //  in the order of their ids.  MakeChannelStates() may leave some with no channel yet
    ChannelState no_state;                          //  for an id without a channel: nobody serves it

    ChannelState &StateOf(ChannelId id)
    {
        if (IsSystemChannel(id))
        {
            return system_states[static_cast<uint32_t>(id)];
        }

        const auto found = found_states.At(static_cast<uint32_t>(id) - SYSTEM_CHANNEL_COUNT);

        return found ? found->get() : no_state;
    }

    template <typename Action>
    void ForEachState(Action &&action)
    {
        for (ChannelState &state : system_states)
        {
            action(state);
        }

        found_states.ForEach([&action](uint32_t, ChannelState &state)
                             {
                                 action(state);
                                 return true;
                             });
    }

    static_assert((PACKET_RING_INDICES_OFFSET % CHANNEL_CONTROL_SIZE) == 0, "the rings start on a page, so that a client gets nothing else");
    static_assert((CHANNEL_EVENT_BIT(GrantTable::MAX_CHANNELS - 1) & (EVENT_HAND_OVER | EVENT_CONSOLE_INPUT | EVENT_COMMAND_FINISHED)) == 0,
                  "an event bit for each channel of a program, below the kernel's");
    static_assert(CHANNEL_EVENT_BIT(GrantTable::MAX_CHANNELS - 1) < EVENT_COMMAND_FINISHED, "the kernel's are the top ones");

    //  The lock is held across the check for a cycle and the Bind().

    task::KernelWaitPolicy::Lock graph_lock;

    struct CallGraph
    {
        ChannelCalls &Of(ChannelId id)
        {
            return StateOf(id).calls_;
        }

        template <typename Action>
        void ForEach(Action &&action)
        {
            ForEachState([&action](ChannelState &state) { action(state.calls_); });
        }
    };

    bool FormsCycle(const ChannelSet &served, const ChannelSet &calls)
    {
        CallGraph graph;

        return WouldFormCycle(graph, served, calls);
    }

    int BindServer(const task::TaskImpl &task, ChannelId id)
    {
        task::KernelWaitPolicy::IRQGuard irqs;
        ChannelState &state = StateOf(id);
        int result = CHANNEL_SUCCESS;

        graph_lock.Lock();

        if (FormsCycle(id, task.Grants().Called()))
        {
            result = CHANNEL_CYCLE;
        }
        else if (!state.channel_.Bind(task.ProcessId(), UnderstoodByServer(task.GrantEntries(), ChannelName(id))))
        {
            result = CHANNEL_BUSY;
        }
        else
        {
            state.calls_.calls_ = task.Grants().Called();
        }

        graph_lock.Unlock();

        return result;
    }

    void UnbindServer(ChannelState &state, uint32_t process_id)
    {
        {
            task::KernelWaitPolicy::IRQGuard irqs;

            graph_lock.Lock();

            if (state.channel_.Server() == process_id)
            {
                state.calls_.calls_ = ChannelSet();
            }

            graph_lock.Unlock();
        }

        state.channel_.Unbind(process_id);
    }

    //  0, for no deadline, only for CHANNEL_WAIT_FOREVER.  Clamped so a value past INT64_MAX can't turn negative.

    uint64_t DeadlineTicks(uint64_t timeout_microseconds)
    {
        if (timeout_microseconds == CHANNEL_WAIT_FOREVER)
        {
            return 0;
        }

        const uint64_t clamped = (timeout_microseconds > static_cast<uint64_t>(INT64_MAX)) ? static_cast<uint64_t>(INT64_MAX) : timeout_microseconds;

        return task::KernelWaitPolicy::DeadlineAfter(microseconds(static_cast<int64_t>(clamped)));
    }

    //  The calling process's memory.

    struct CallerMemory
    {
        static bool CopyFromCaller(void *to, const void *from, size_t length)
        {
            return task::CopyToKernelSpaceFromUserSpace(to, reinterpret_cast<uint64_t>(from), length);
        }

        static bool CopyToCaller(void *to, const void *from, size_t length)
        {
            return task::CopyToUserSpaceFromKernelSpace(reinterpret_cast<uint64_t>(to), from, length);
        }
    };

    size_t MemorySize(ChannelId id)
    {
        return CHANNEL_DATA_OFFSET + ChannelDataSize(id);
    }

    //  Where a process has the channel that its 'handle' stands for.

    uint64_t ChannelWindow(uint32_t handle)
    {
        return USER_CHANNEL_BASE + (static_cast<uint64_t>(handle) * USER_CHANNEL_SLOT);
    }

    uint64_t RingsWindow(uint32_t handle)
    {
        return ChannelWindow(handle) + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET;
    }

    //  The caller's side of a channel it is a client of.

    struct ChannelClient
    {
        ChannelGrant grant_;
        task::ChannelConnection &connection_;

        task::Channel &Channel() const
        {
            return StateOf(grant_.channel_).channel_;
        }
    };

    //  The channel that the caller's handle stands for, if it is connected to it.

    minstd::optional<ChannelClient> ClientOf(task::TaskImpl &task, uint32_t handle)
    {
        const minstd::optional<ChannelGrant> grant = task.Grants().Channel(handle);

        if (!grant || !task.ConnectedChannels()[handle])
        {
            return minstd::nullopt;
        }

        return ChannelClient{.grant_ = *grant, .connection_ = *task.ConnectedChannels()[handle]};
    }

    constexpr size_t RINGS_SIZE = PACKET_RING_DATA_SIZE - PACKET_RING_INDICES_OFFSET;

    //  Once 'process_id' has them mapped no more.

    void ReleaseRings(ChannelState &state, uint32_t process_id)
    {
        uint32_t expected = process_id;

        state.ring_client_.compare_exchange_strong(expected, 0, minstd::memory_order_acq_rel);
    }

    //  What the client reads on the driver's exit, which may have left the status half written.  Only while the driver, which has
    //      stopped, still counts as the channel's server.

    void ShowNoDriver(ChannelState &state)
    {
        volatile PacketRingStatus *status =
            reinterpret_cast<volatile PacketRingStatus *>(state.channel_.Memory() + CHANNEL_DATA_OFFSET + PACKET_RING_STATUS_OFFSET);
        const uint32_t writing = status->sequence | 1;

        status->sequence = writing;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        status->token = 0;
        status->link_up = 0;
        __atomic_store_n(&status->sequence, writing + 1, __ATOMIC_RELEASE);
    }

    //  'action' on each channel in 'set', until one returns false.

    template <typename Action>
    bool ForEachChannel(const ChannelSet &set, Action &&action)
    {
        return set.ForEach([&action](ChannelId id) { return action(StateOf(id)); });
    }

    //  Before each receive.

    void BeginServing(task::Channel &channel)
    {
        if (channel.BeginServing())
        {
            NotifyProgramServing();
        }
    }

    //  The control page and the data area.  A channel keeps what it has.

    bool GiveMemory(ChannelId id, const ChannelShape &shape)
    {
        ChannelState &state = StateOf(id);
        const size_t size = CHANNEL_DATA_OFFSET + shape.data_size_;

        if (state.memory_ != 0)
        {
            return true;
        }

        MemoryPagePointer memory = MemoryModel::AllocateUserFrame(size);

        if (memory == 0)
        {
            return false;
        }

        memset(static_cast<uint8_t *>(memory), 0, size);

        state.channel_.SetMemory(static_cast<uint8_t *>(memory), shape.data_size_);
        state.memory_ = memory.Physical();

        return true;
    }
}

void InitializeChannels()
{
    for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
    {
        if (!GiveMemory(channel.id_, channel.shape_))
        {
            LogError("Channel '%s': no memory for it\n", channel.name_.data());
        }
    }
}

bool MakeChannelStates()
{
    const uint32_t wanted = ChannelCount() - SYSTEM_CHANNEL_COUNT;

    while (found_states.Size() < wanted)
    {
        if (!found_states.Append())
        {
            return false;
        }
    }

    return true;
}

bool AddChannel(ChannelId id, const ChannelShape &shape)
{
    if (ShapeOfChannel(id) || !MakeChannelStates() || !GiveMemory(id, shape))
    {
        return false;
    }

    SetChannelShape(id, shape);

    return true;
}

task::Channel &GetChannel(ChannelId id)
{
    return StateOf(id).channel_;
}

void SetChannelListener(ChannelId id, task::ChannelListener *listener)
{
    if (id < static_cast<ChannelId>(ChannelCount()))
    {
        StateOf(id).listener_ = listener;
    }
}

//  Tasks that were never forked have process id 0, the same as an unserved channel's.

minstd::optional<ChannelId> ServedChannel(const task::TaskImpl &task, uint32_t handle)
{
    const minstd::optional<ChannelGrant> grant = task.Grants().Channel(handle);

    if (!grant || !grant->serves_ || (task.ProcessId() == 0) || (GetChannel(grant->channel_).Server() != task.ProcessId()))
    {
        return minstd::nullopt;
    }

    return grant->channel_;
}

ChannelSet ChannelsServedBy(uint32_t process_id)
{
    ChannelSet served;
    const uint32_t count = ChannelCount();

    for (uint32_t id = 0; id < count; id++)
    {
        if ((process_id != 0) && (GetChannel(static_cast<ChannelId>(id)).Server() == process_id))
        {
            served.Add(static_cast<ChannelId>(id));
        }
    }

    return served;
}

int OpenChannel(task::TaskImpl &task, const char *name, uint32_t &handle, uint64_t &memory, uint64_t &data_size)
{
    const minstd::optional<ChannelId> found = FindChannel(minstd::string_view(name));

    if (!found)
    {
        return CHANNEL_NOT_FOUND;
    }

    const ChannelId id = *found;

    const minstd::optional<uint32_t> granted = task.Grants().HandleToServe(id);

    if (!granted)
    {
        return CHANNEL_NOT_PERMITTED;
    }

    ChannelState &state = StateOf(id);
    task::Channel &channel = state.channel_;
    const uint32_t process_id = task.ProcessId();
    AddressSpace *space = task.UserAddressSpace();

    //  Served but not mapped: given to it in a driver swap.

    const bool reopened = (channel.Server() == process_id) && (space != nullptr) && space->IsMapped(ChannelWindow(*granted));

    if (!ShapeOfChannel(id) || (state.memory_ == 0))
    {
        return CHANNEL_NO_MEMORY;
    }

    const int bound = BindServer(task, id);

    if (bound != CHANNEL_SUCCESS)
    {
        return bound;
    }

    handle = *granted;
    memory = ChannelWindow(*granted);
    data_size = channel.DataSize();

    if (reopened)
    {
        return CHANNEL_SUCCESS;
    }

    //  Cacheable, as it is for the kernel, which does no maintenance on it.

    if ((space == nullptr) ||
        !space->MapPages(memory, state.memory_, MemorySize(id),
                         Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, MemoryAttribute::NORMAL))
    {
        UnbindServer(state, process_id);
        return CHANNEL_NO_MEMORY;
    }

    return CHANNEL_SUCCESS;
}

int ReceiveOnChannel(task::TaskImpl &task, uint32_t handle, uint64_t timeout_microseconds, size_t &data_length)
{
    const minstd::optional<ChannelId> served = ServedChannel(task, handle);

    if (!served)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    task::Channel &channel = GetChannel(*served);

    BeginServing(channel);

    return channel.ReceiveUntil(DeadlineTicks(timeout_microseconds), data_length);
}

int ReceiveFromClients(task::TaskImpl &task, uint32_t handle, uint64_t timeout_microseconds, task::ChannelReceipt &receipt)
{
    const minstd::optional<ChannelId> served = ServedChannel(task, handle);

    if (!served)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    task::Channel &channel = GetChannel(*served);

    BeginServing(channel);

    return channel.ReceiveFrom(DeadlineTicks(timeout_microseconds), receipt);
}

int ConnectToChannel(task::TaskImpl &task, const char *name, uint32_t &handle, uint64_t &data_size)
{
    const minstd::optional<ChannelId> found = FindChannel(minstd::string_view(name));

    if (!found)
    {
        return CHANNEL_NOT_FOUND;
    }

    const ChannelId id = *found;

    const minstd::optional<uint32_t> granted = task.Grants().HandleToCall(id);

    if (!granted)
    {
        return CHANNEL_NOT_PERMITTED;
    }

    //  Its data size isn't known yet, and a connection keeps the one that it was told.

    if (!ShapeOfChannel(id))
    {
        return CHANNEL_NO_SERVER;
    }

    minstd::unique_ptr<task::ChannelConnection> &connection = task.ConnectedChannels()[*granted];

    if (!connection)
    {
        connection = make_dynamic_unique<task::ChannelConnection>(task.ProcessId(), task.Events(), CHANNEL_EVENT_BIT(*granted),
                                                                  ChannelScopes(task.GrantEntries(), ChannelName(id)));

        if (!connection)
        {
            return CHANNEL_NO_MEMORY;
        }

        GetChannel(id).Connect(*connection);
    }

    handle = *granted;
    data_size = GetChannel(id).DataSize();

    return CHANNEL_SUCCESS;
}

int CallOnChannel(task::TaskImpl &task, uint32_t handle, task::ChannelCall &call, uint64_t timeout_microseconds)
{
    const minstd::optional<ChannelClient> client = ClientOf(task, handle);

    if (!client)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    const int result = client->Channel().CallAs<CallerMemory>(client->connection_, call, DeadlineTicks(timeout_microseconds));

    client->connection_.SetServerHung((result == CHANNEL_TIMED_OUT) && (timeout_microseconds >= CHANNEL_HUNG_US));

    return result;
}

void task::ProcessEvents::Raise(uint64_t events)
{
    events_.Raise(events);

    ForEachState([this](ChannelState &state)
                 {
                     if ((process_id_ != 0) && (state.channel_.Server() == process_id_))
                     {
                         state.channel_.Signal();
                     }
                 });
}

int task::ProcessEvents::Wait(uint64_t deadline_ticks, uint64_t &events)
{
    return events_.Wait(deadline_ticks, events);
}

uint64_t task::ProcessEvents::Take()
{
    return events_.Take();
}

void RaiseProcessEvents(const UUID &task_id, uint64_t events)
{
    if (auto found = task::GetTaskManager().FindTask(task_id))
    {
        static_cast<task::TaskImpl &>(*found).Events().Raise(events);
    }
}

int NotifyOnChannel(task::TaskImpl &task, uint32_t handle, uint32_t client)
{
    if (client != CHANNEL_SERVER)
    {
        const minstd::optional<ChannelId> served = ServedChannel(task, handle);

        if (!served)
        {
            return CHANNEL_INVALID_HANDLE;
        }

        return GetChannel(*served).NotifyClient(client) ? CHANNEL_SUCCESS : CHANNEL_NO_CLIENT;
    }

    const minstd::optional<ChannelClient> caller = ClientOf(task, handle);

    if (!caller)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    if (!MayUseRings(caller->grant_))
    {
        return CHANNEL_NOT_PERMITTED;
    }

    if (caller->Channel().Server() == 0)
    {
        return CHANNEL_NO_SERVER;
    }

    caller->Channel().Signal();

    return CHANNEL_SUCCESS;
}

int MapChannelRings(task::TaskImpl &task, uint32_t handle, uint64_t &data)
{
    const minstd::optional<ChannelClient> client = ClientOf(task, handle);

    if (!client)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    if (!MayUseRings(client->grant_))
    {
        return CHANNEL_NOT_PERMITTED;
    }

    ChannelState &state = StateOf(client->grant_.channel_);

    if (state.memory_ == 0)
    {
        return CHANNEL_NO_MEMORY;
    }

    uint32_t holder = 0;

    if (!state.ring_client_.compare_exchange_strong(holder, task.ProcessId(), minstd::memory_order_acq_rel))
    {
        if (holder != task.ProcessId())
        {
            return CHANNEL_BUSY;
        }
    }
    else
    {
        AddressSpace *space = task.UserAddressSpace();

        if ((space == nullptr) ||
            !space->MapPages(RingsWindow(handle), state.memory_ + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET, RINGS_SIZE,
                             Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, MemoryAttribute::NORMAL))
        {
            ReleaseRings(state, task.ProcessId());
            return CHANNEL_NO_MEMORY;
        }
    }

    data = ChannelWindow(handle) + CHANNEL_DATA_OFFSET;

    return CHANNEL_SUCCESS;
}

bool RingsTaken(ChannelId id)
{
    return StateOf(id).ring_client_.load(minstd::memory_order_acquire) != 0;
}

int WaitForEvents(task::TaskImpl &task, uint64_t timeout_microseconds, uint64_t &events)
{
    if (timeout_microseconds == EVENT_NO_WAIT)
    {
        events = task.Events().Take();
        return (events != 0) ? CHANNEL_SUCCESS : CHANNEL_TIMED_OUT;
    }

    return task.Events().Wait(DeadlineTicks(timeout_microseconds), events);
}

int RestartHungServer(task::TaskImpl &task, uint32_t handle)
{
    const minstd::optional<ChannelClient> client = ClientOf(task, handle);

    if (!client)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    const ChannelId id = client->grant_.channel_;
    const bool has_rings = StateOf(id).ring_client_.load(minstd::memory_order_acquire) == task.ProcessId();

    if (!client->grant_.restart_server_ || (!client->connection_.ServerHung() && !has_rings))
    {
        return CHANNEL_NOT_PERMITTED;
    }

    client->connection_.SetServerHung(false);
    RestartServer(id);

    return CHANNEL_SUCCESS;
}

int ReplyOnChannel(task::TaskImpl &task, uint32_t handle, uint64_t length, uint64_t data_length)
{
    const minstd::optional<ChannelId> served = ServedChannel(task, handle);

    return served ? GetChannel(*served).Reply(length, data_length) : CHANNEL_INVALID_HANDLE;
}

int ReadClientScopes(task::TaskImpl &task, uint32_t handle, uint32_t client, minstd::byte_region scopes, size_t &length)
{
    const minstd::optional<ChannelId> served = ServedChannel(task, handle);

    length = 0;

    return served ? GetChannel(*served).ScopesOf(client, scopes, length) : CHANNEL_INVALID_HANDLE;
}

int PostOnChannel(task::TaskImpl &task, uint32_t handle, const uint8_t *message, size_t length)
{
    const minstd::optional<ChannelId> served = ServedChannel(task, handle);

    if (!served)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    task::ChannelListener *listener = StateOf(*served).listener_;

    if (listener == nullptr)
    {
        return CHANNEL_NO_LISTENER;
    }

    if (length > CHANNEL_POST_MAX)
    {
        return CHANNEL_TOO_LONG;
    }

    listener->Posted(message, length);

    return CHANNEL_SUCCESS;
}

void CloseChannelAdmission(const ChannelSet &set, microseconds limit)
{
    const uint64_t until = task::KernelWaitPolicy::DeadlineAfter(limit);

    ForEachChannel(set, [until](ChannelState &state)
                   {
                       state.channel_.CloseAdmission(until);
                       return true;
                   });
}

void CloseChannelAdmissionUntilServed(const ChannelSet &set, microseconds limit)
{
    const uint64_t until = task::KernelWaitPolicy::DeadlineAfter(limit);

    ForEachChannel(set, [until](ChannelState &state)
                   {
                       state.channel_.CloseAdmissionUntilServed(until);
                       return true;
                   });
}

void ParkCallersWhenServerExits(const ChannelSet &set, microseconds limit)
{
    ForEachChannel(set, [limit](ChannelState &state)
                   {
                       state.channel_.ParkWhenServerExits(limit);
                       return true;
                   });
}

void NotifyChannelServerExiting(uint32_t process_id)
{
    ForEachState([process_id](ChannelState &state) { state.channel_.ServerExiting(process_id); });
}

void OpenChannelAdmission(const ChannelSet &set)
{
    ForEachChannel(set, [](ChannelState &state)
                   {
                       state.channel_.OpenAdmission();
                       return true;
                   });
}

bool ChannelAdmissionClosed(const ChannelSet &set)
{
    return !ForEachChannel(set, [](ChannelState &state) { return !state.channel_.AdmissionClosed(); });
}

bool PrepareChannels(task::TaskImpl &task)
{
    AddressSpace *space = task.UserAddressSpace();

    if (space == nullptr)
    {
        return false;
    }

    for (uint32_t handle = 0; handle < task.Grants().Channels().size(); handle++)
    {
        const ChannelGrant grant = *task.Grants().Channel(handle);

        if (grant.serves_ ? !space->PrepareTables(ChannelWindow(handle), MemorySize(grant.channel_))
                          : (MayUseRings(grant) && !space->PrepareTables(RingsWindow(handle), RINGS_SIZE)))
        {
            return false;
        }
    }

    return true;
}

int AwaitIdleChannels(task::TaskImpl &task)
{
    int result = CHANNEL_SUCCESS;

    ForEachChannel(ChannelsServedBy(task.ProcessId()), [&result](ChannelState &state)
                   {
                       result = state.channel_.AwaitIdle();
                       return result == CHANNEL_SUCCESS;
                   });

    return result;
}

void SurrenderChannels(task::TaskImpl &task)
{
    for (uint32_t handle = 0; handle < task.Grants().Channels().size(); handle++)
    {
        const ChannelGrant grant = *task.Grants().Channel(handle);
        ChannelState &state = StateOf(grant.channel_);

        if (grant.serves_)
        {
            if (ServedChannel(task, handle))
            {
                task.UserAddressSpace()->UnmapPages(ChannelWindow(handle), MemorySize(grant.channel_));
            }

            continue;
        }

        if (state.ring_client_.load(minstd::memory_order_acquire) == task.ProcessId())
        {
            task.UserAddressSpace()->UnmapPages(RingsWindow(handle), RINGS_SIZE);
            ReleaseRings(state, task.ProcessId());
        }

        //  Now, not when it is reaped: a NIC's driver takes no new client before it hears that the old one has gone.

        state.channel_.Disconnect(minstd::move(task.ConnectedChannels()[handle]));
    }
}

bool ServerWouldCallItself(const ChannelSet &served, const ChannelSet &calls)
{
    task::KernelWaitPolicy::IRQGuard irqs;

    graph_lock.Lock();

    const bool cycle = FormsCycle(served, calls);

    graph_lock.Unlock();

    return cycle;
}

bool RebindChannels(const ChannelSet &set, uint32_t from, const task::TaskImpl &successor)
{
    const ChannelSet &calls = successor.Grants().Called();

    task::KernelWaitPolicy::IRQGuard irqs;

    graph_lock.Lock();

    const bool rebound = !FormsCycle(set, calls) &&
                         set.ForEach([&calls, from, &successor](ChannelId id)
                                     {
                                         ChannelState &state = StateOf(id);

                                         if (!state.channel_.Rebind(from, successor.ProcessId(), UnderstoodByServer(successor.GrantEntries(), ChannelName(id))))
                                         {
                                             return false;
                                         }

                                         state.calls_.calls_ = calls;

                                         return true;
                                     });

    graph_lock.Unlock();

    return rebound;
}

void NotifyChannelsReset(const ChannelSet &set)
{
    ForEachChannel(set, [](ChannelState &state)
                   {
                       if (state.listener_ != nullptr)
                       {
                           state.listener_->Released();
                       }

                       return true;
                   });
}

void ReleaseChannels(task::TaskImpl &task)
{
    const uint32_t process_id = task.ProcessId();

    for (uint32_t handle = 0; handle < task.Grants().Channels().size(); handle++)
    {
        const ChannelGrant grant = *task.Grants().Channel(handle);
        ChannelState &state = StateOf(grant.channel_);

        if (!grant.serves_)
        {
            ReleaseRings(state, process_id);
            state.channel_.Disconnect(minstd::move(task.ConnectedChannels()[handle]));
            continue;
        }

        const bool served = (process_id != 0) && (state.channel_.Server() == process_id);

        if (served && HasPacketRings(grant.channel_))
        {
            ShowNoDriver(state);
        }

        UnbindServer(state, process_id);

        if (served && (state.listener_ != nullptr))
        {
            state.listener_->Released();
        }
    }
}
