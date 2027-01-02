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

    constexpr bool DataSizesAreValid()
    {
        for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
        {
            const size_t size = ChannelDataSize(static_cast<ChannelId>(id));

            if ((size > CHANNEL_DATA_MAX) || ((size % CHANNEL_CONTROL_SIZE) != 0))
            {
                return false;
            }
        }

        return true;
    }

    static_assert(DataSizesAreValid(), "a channel's data area is whole pages, at most CHANNEL_DATA_MAX");

    task::Channel channels[static_cast<uint32_t>(ChannelId::COUNT)];
    task::ChannelListener *listeners[static_cast<uint32_t>(ChannelId::COUNT)] = {};
    uint64_t channel_memory[static_cast<uint32_t>(ChannelId::COUNT)];       //  physical; 0 if it has none

    //  The client that has a channel's packet rings mapped, or 0.

    minstd::atomic<uint32_t> ring_clients[static_cast<uint32_t>(ChannelId::COUNT)];

    static_assert((PACKET_RING_INDICES_OFFSET % CHANNEL_CONTROL_SIZE) == 0, "the rings start on a page, so that a client gets nothing else");
    static_assert((CHANNEL_EVENT_BIT(GrantTable::MAX_CHANNELS - 1) & (EVENT_HAND_OVER | EVENT_CONSOLE_INPUT | EVENT_COMMAND_FINISHED)) == 0,
                  "an event bit for each channel of a program, below the kernel's");
    static_assert(CHANNEL_EVENT_BIT(GrantTable::MAX_CHANNELS - 1) < EVENT_COMMAND_FINISHED, "the kernel's are the top ones");

    //  What the process serving each channel may call.  The lock is held across the check for a cycle and the Bind().

    task::KernelWaitPolicy::Lock graph_lock;
    ChannelCallGraph call_graph = {};

    int BindServer(const task::TaskImpl &task, ChannelId id)
    {
        task::KernelWaitPolicy::IRQGuard irqs;
        int result = CHANNEL_SUCCESS;

        graph_lock.Lock();

        if (WouldFormCycle(call_graph, id, task.Grants().Called()))
        {
            result = CHANNEL_CYCLE;
        }
        else if (!channels[static_cast<uint32_t>(id)].Bind(task.ProcessId(), UnderstoodByServer(task.GrantEntries(), ChannelName(id))))
        {
            result = CHANNEL_BUSY;
        }
        else
        {
            call_graph[static_cast<uint32_t>(id)] = task.Grants().Called();
        }

        graph_lock.Unlock();

        return result;
    }

    void UnbindServer(ChannelId id, uint32_t process_id)
    {
        task::Channel &channel = channels[static_cast<uint32_t>(id)];

        {
            task::KernelWaitPolicy::IRQGuard irqs;

            graph_lock.Lock();

            if (channel.Server() == process_id)
            {
                call_graph[static_cast<uint32_t>(id)] = ChannelSet();
            }

            graph_lock.Unlock();
        }

        channel.Unbind(process_id);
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
            return channels[static_cast<uint32_t>(grant_.channel_)];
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

    void ReleaseRings(uint32_t id, uint32_t process_id)
    {
        uint32_t expected = process_id;

        ring_clients[id].compare_exchange_strong(expected, 0, minstd::memory_order_acq_rel);
    }

    //  What the client reads on the driver's exit, which may have left the status half written.  Only while the driver, which has
    //      stopped, still counts as the channel's server.

    void ShowNoDriver(ChannelId id)
    {
        volatile PacketRingStatus *status =
            reinterpret_cast<volatile PacketRingStatus *>(channels[static_cast<uint32_t>(id)].Memory() + CHANNEL_DATA_OFFSET + PACKET_RING_STATUS_OFFSET);
        const uint32_t writing = status->sequence | 1;

        status->sequence = writing;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        status->token = 0;
        status->link_up = 0;
        __atomic_store_n(&status->sequence, writing + 1, __ATOMIC_RELEASE);
    }

    //  'action' on the index of each channel in 'set', until one returns false.

    template <typename Action>
    bool ForEachChannel(const ChannelSet &set, Action &&action)
    {
        return set.ForEach([&action](ChannelId id) { return action(static_cast<uint32_t>(id)); });
    }

    //  Before each receive.

    void BeginServing(task::Channel &channel)
    {
        if (channel.BeginServing())
        {
            NotifyProgramServing();
        }
    }
}

void InitializeChannels()
{
    for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
    {
        const size_t size = MemorySize(static_cast<ChannelId>(id));
        MemoryPagePointer memory = MemoryModel::AllocateUserFrame(size);

        if (memory == 0)
        {
            LogError("Channel '%s': no memory for it\n", ChannelName(static_cast<ChannelId>(id)).data());
            continue;
        }

        memset(static_cast<uint8_t *>(memory), 0, size);

        channel_memory[id] = memory.Physical();
        channels[id].SetMemory(static_cast<uint8_t *>(memory), ChannelDataSize(static_cast<ChannelId>(id)));
    }
}

task::Channel &GetChannel(ChannelId id)
{
    return channels[static_cast<uint32_t>(id)];
}

void SetChannelListener(ChannelId id, task::ChannelListener *listener)
{
    if (id < ChannelId::COUNT)
    {
        listeners[static_cast<uint32_t>(id)] = listener;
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

    for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
    {
        if ((process_id != 0) && (channels[id].Server() == process_id))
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

    task::Channel &channel = channels[static_cast<uint32_t>(id)];
    const uint32_t process_id = task.ProcessId();
    AddressSpace *space = task.UserAddressSpace();

    //  Served but not mapped: given to it in a driver swap.

    const bool reopened = (channel.Server() == process_id) && (space != nullptr) && space->IsMapped(ChannelWindow(*granted));

    if (channel_memory[static_cast<uint32_t>(id)] == 0)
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
        !space->MapPages(memory, channel_memory[static_cast<uint32_t>(id)], MemorySize(id),
                         Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, MemoryAttribute::NORMAL))
    {
        UnbindServer(id, process_id);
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

    minstd::unique_ptr<task::ChannelConnection> &connection = task.ConnectedChannels()[*granted];

    if (!connection)
    {
        connection = make_dynamic_unique<task::ChannelConnection>(task.ProcessId(), task.Events(), CHANNEL_EVENT_BIT(*granted),
                                                                  ChannelScopes(task.GrantEntries(), ChannelName(id)));

        if (!connection)
        {
            return CHANNEL_NO_MEMORY;
        }

        channels[static_cast<uint32_t>(id)].Connect(*connection);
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

    for (task::Channel &channel : channels)
    {
        if ((process_id_ != 0) && (channel.Server() == process_id_))
        {
            channel.Signal();
        }
    }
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

    const uint32_t id = static_cast<uint32_t>(client->grant_.channel_);

    if (channel_memory[id] == 0)
    {
        return CHANNEL_NO_MEMORY;
    }

    uint32_t holder = 0;

    if (!ring_clients[id].compare_exchange_strong(holder, task.ProcessId(), minstd::memory_order_acq_rel))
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
            !space->MapPages(RingsWindow(handle), channel_memory[id] + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET, RINGS_SIZE,
                             Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, MemoryAttribute::NORMAL))
        {
            ReleaseRings(id, task.ProcessId());
            return CHANNEL_NO_MEMORY;
        }
    }

    data = ChannelWindow(handle) + CHANNEL_DATA_OFFSET;

    return CHANNEL_SUCCESS;
}

bool RingsTaken(ChannelId id)
{
    return ring_clients[static_cast<uint32_t>(id)].load(minstd::memory_order_acquire) != 0;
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
    const bool has_rings = ring_clients[static_cast<uint32_t>(id)].load(minstd::memory_order_acquire) == task.ProcessId();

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

    task::ChannelListener *listener = listeners[static_cast<uint32_t>(*served)];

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

    ForEachChannel(set, [until](uint32_t id)
                   {
                       channels[id].CloseAdmission(until);
                       return true;
                   });
}

void CloseChannelAdmissionUntilServed(const ChannelSet &set, microseconds limit)
{
    const uint64_t until = task::KernelWaitPolicy::DeadlineAfter(limit);

    ForEachChannel(set, [until](uint32_t id)
                   {
                       channels[id].CloseAdmissionUntilServed(until);
                       return true;
                   });
}

void ParkCallersWhenServerExits(const ChannelSet &set, microseconds limit)
{
    ForEachChannel(set, [limit](uint32_t id)
                   {
                       channels[id].ParkWhenServerExits(limit);
                       return true;
                   });
}

void NotifyChannelServerExiting(uint32_t process_id)
{
    for (task::Channel &channel : channels)
    {
        channel.ServerExiting(process_id);
    }
}

void OpenChannelAdmission(const ChannelSet &set)
{
    ForEachChannel(set, [](uint32_t id)
                   {
                       channels[id].OpenAdmission();
                       return true;
                   });
}

bool ChannelAdmissionClosed(const ChannelSet &set)
{
    return !ForEachChannel(set, [](uint32_t id) { return !channels[id].AdmissionClosed(); });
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

    ForEachChannel(ChannelsServedBy(task.ProcessId()), [&result](uint32_t id)
                   {
                       result = channels[id].AwaitIdle();
                       return result == CHANNEL_SUCCESS;
                   });

    return result;
}

void SurrenderChannels(task::TaskImpl &task)
{
    for (uint32_t handle = 0; handle < task.Grants().Channels().size(); handle++)
    {
        const ChannelGrant grant = *task.Grants().Channel(handle);
        const uint32_t id = static_cast<uint32_t>(grant.channel_);

        if (grant.serves_)
        {
            if (ServedChannel(task, handle))
            {
                task.UserAddressSpace()->UnmapPages(ChannelWindow(handle), MemorySize(grant.channel_));
            }

            continue;
        }

        if (ring_clients[id].load(minstd::memory_order_acquire) == task.ProcessId())
        {
            task.UserAddressSpace()->UnmapPages(RingsWindow(handle), RINGS_SIZE);
            ReleaseRings(id, task.ProcessId());
        }

        //  Now, not when it is reaped: a NIC's driver takes no new client before it hears that the old one has gone.

        channels[id].Disconnect(minstd::move(task.ConnectedChannels()[handle]));
    }
}

bool ServerWouldCallItself(const ChannelSet &served, const ChannelSet &calls)
{
    task::KernelWaitPolicy::IRQGuard irqs;

    graph_lock.Lock();

    const bool cycle = WouldFormCycle(call_graph, served, calls);

    graph_lock.Unlock();

    return cycle;
}

bool RebindChannels(const ChannelSet &set, uint32_t from, const task::TaskImpl &successor)
{
    const ChannelSet &calls = successor.Grants().Called();

    task::KernelWaitPolicy::IRQGuard irqs;

    graph_lock.Lock();

    const bool rebound = !WouldFormCycle(call_graph, set, calls) &&
                         ForEachChannel(set, [&calls, from, &successor](uint32_t id)
                                        {
                                            if (!channels[id].Rebind(from, successor.ProcessId(), UnderstoodByServer(successor.GrantEntries(), ChannelName(static_cast<ChannelId>(id)))))
                                            {
                                                return false;
                                            }

                                            call_graph[id] = calls;

                                            return true;
                                        });

    graph_lock.Unlock();

    return rebound;
}

void NotifyChannelsReset(const ChannelSet &set)
{
    ForEachChannel(set, [](uint32_t id)
                   {
                       if (listeners[id] != nullptr)
                       {
                           listeners[id]->Released();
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
        const uint32_t id = static_cast<uint32_t>(grant.channel_);

        if (!grant.serves_)
        {
            ReleaseRings(id, process_id);
            channels[id].Disconnect(minstd::move(task.ConnectedChannels()[handle]));
            continue;
        }

        const bool served = (process_id != 0) && (channels[id].Server() == process_id);

        if (served && HasPacketRings(grant.channel_))
        {
            ShowNoDriver(grant.channel_);
        }

        UnbindServer(grant.channel_, process_id);

        if (served && (listeners[id] != nullptr))
        {
            listeners[id]->Released();
        }
    }
}
