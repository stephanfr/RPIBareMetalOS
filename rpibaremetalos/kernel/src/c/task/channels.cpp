// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "task/channels.h"

#include <string.h>

#include "devices/log.h"
#include "heaps.h"
#include "platform/address_space_layout.h"
#include "platform/memory_model.h"
#include "services/driver_manager.h"
#include "task/channel_graph.h"
#include "task/task_impl.h"
#include "task/user_access.h"
#include "uapi/channels.h"
#include "uapi/console.h"
#include "uapi/hw_rng.h"
#include "uapi/packet_ring.h"
#include "uapi/sd_card.h"
#include "uapi/usb.h"

namespace
{
    static_assert(static_cast<uint64_t>(ChannelId::COUNT) * USER_CHANNEL_SLOT <= USER_CHANNEL_TOP - USER_CHANNEL_BASE, "a slot per channel");
    static_assert(CHANNEL_DATA_OFFSET + CHANNEL_DATA_MAX <= USER_CHANNEL_SLOT, "a channel's memory fits its slot");

    //  The USB driver's limits are EL2's: the window check and the filter refuse anything larger.

    static_assert(USB_MAX_TRANSFER == HYPERVISOR_USB_MAX_TRANSFER, "the USB driver's transfer limit is EL2's");
    static_assert(USB_MAX_PACKET == HYPERVISOR_USB_MAX_PACKET, "the USB driver's packet limit is EL2's");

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
    static_assert(static_cast<uint32_t>(ChannelId::COUNT) <= 64, "an event bit per channel");

    //  What the process serving each channel may call.  The lock is held across the check for a cycle and the Bind().

    task::KernelWaitPolicy::Lock graph_lock;
    ChannelCallGraph call_graph = {};

    int BindServer(const task::TaskImpl &task, ChannelId id)
    {
        task::KernelWaitPolicy::IRQGuard irqs;
        int result = CHANNEL_SUCCESS;

        graph_lock.Lock();

        if (WouldFormCycle(call_graph, id, task.GrantedChannels().calls_))
        {
            result = CHANNEL_CYCLE;
        }
        else if (!channels[static_cast<uint32_t>(id)].Bind(task.ProcessId()))
        {
            result = CHANNEL_BUSY;
        }
        else
        {
            call_graph[static_cast<uint32_t>(id)] = task.GrantedChannels().calls_;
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
                call_graph[static_cast<uint32_t>(id)] = NO_CHANNEL_CAPABILITIES;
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

    //  The channel 'handle' names, if the caller serves it.  Tasks that were never forked have process id 0, the same as
    //      an unserved channel's.

    task::Channel *ServedChannel(const task::TaskImpl &task, uint32_t handle)
    {
        if ((handle >= static_cast<uint32_t>(ChannelId::COUNT)) || (task.ProcessId() == 0) || (channels[handle].Server() != task.ProcessId()))
        {
            return nullptr;
        }

        return &channels[handle];
    }

    uint64_t ChannelWindow(ChannelId id)
    {
        return USER_CHANNEL_BASE + (static_cast<uint64_t>(id) * USER_CHANNEL_SLOT);
    }

    //  Of a ring client's mapping, in its own window for the channel: it can't serve what it calls.

    uint64_t RingsWindow(ChannelId id)
    {
        return ChannelWindow(id) + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET;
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

    //  'action' on the id of each channel in 'capabilities', until one returns false.

    template <typename Action>
    bool ForEachChannel(ChannelCapabilities capabilities, Action &&action)
    {
        for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
        {
            if (((capabilities & CapabilityFor(static_cast<ChannelId>(id))) != 0) && !action(id))
            {
                return false;
            }
        }

        return true;
    }

    //  Before each receive.

    void BeginServing(task::Channel &channel)
    {
        if (channel.BeginServing())
        {
            NotifyDriverServing();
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

uint64_t ChannelDataPhysical(ChannelId id)
{
    if ((id >= ChannelId::COUNT) || (channel_memory[static_cast<uint32_t>(id)] == 0))
    {
        return 0;
    }

    return channel_memory[static_cast<uint32_t>(id)] + CHANNEL_DATA_OFFSET;
}

void SetChannelListener(ChannelId id, task::ChannelListener *listener)
{
    if (id < ChannelId::COUNT)
    {
        listeners[static_cast<uint32_t>(id)] = listener;
    }
}

bool ServesChannel(const task::TaskImpl &task, uint32_t handle)
{
    return ServedChannel(task, handle) != nullptr;
}

int OpenChannel(task::TaskImpl &task, const char *name, uint32_t &handle, uint64_t &memory, uint64_t &data_size)
{
    const minstd::optional<ChannelId> found = FindChannel(minstd::string_view(name));

    if (!found)
    {
        return CHANNEL_NOT_FOUND;
    }

    const ChannelId id = *found;

    if ((task.GrantedChannels().serves_ & CapabilityFor(id)) == 0)
    {
        return CHANNEL_NOT_PERMITTED;
    }

    task::Channel &channel = channels[static_cast<uint32_t>(id)];
    const uint32_t process_id = task.ProcessId();
    AddressSpace *space = task.UserAddressSpace();

    //  Served but not mapped: given to it in a driver swap.

    const bool reopened = (channel.Server() == process_id) && (space != nullptr) && space->IsMapped(ChannelWindow(id));

    if (channel_memory[static_cast<uint32_t>(id)] == 0)
    {
        return CHANNEL_NO_MEMORY;
    }

    const int bound = BindServer(task, id);

    if (bound != CHANNEL_SUCCESS)
    {
        return bound;
    }

    handle = static_cast<uint32_t>(id);
    memory = ChannelWindow(id);
    data_size = channel.DataSize();

    if (reopened)
    {
        return CHANNEL_SUCCESS;
    }

    //  The USB channel's data area is the controller's DMA window: the driver maps it Normal non-cacheable, so the
    //      controller's writes are visible to it without cache maintenance it has no privilege to do.  The control page
    //      is cacheable for every driver, as it is for the kernel, which does no maintenance on it.

    const MemoryAttribute data_attribute = (id == ChannelId::USB) ? MemoryAttribute::NORMAL_NO_CACHING : MemoryAttribute::NORMAL;
    const uint64_t physical = channel_memory[static_cast<uint32_t>(id)];

    if ((space == nullptr) ||
        !space->MapPages(memory, physical, CHANNEL_DATA_OFFSET, Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false,
                         MemoryAttribute::NORMAL) ||
        ((data_size != 0) &&
         !space->MapPages(memory + CHANNEL_DATA_OFFSET, physical + CHANNEL_DATA_OFFSET, data_size,
                          Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, data_attribute)))
    {
        if (space != nullptr)
        {
            space->UnmapPages(memory, CHANNEL_DATA_OFFSET);
        }

        UnbindServer(id, process_id);
        return CHANNEL_NO_MEMORY;
    }

    return CHANNEL_SUCCESS;
}

int ReceiveOnChannel(task::TaskImpl &task, uint32_t handle, uint64_t timeout_microseconds, size_t &data_length)
{
    task::Channel *channel = ServedChannel(task, handle);

    if (channel == nullptr)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    BeginServing(*channel);

    return channel->ReceiveUntil(DeadlineTicks(timeout_microseconds), data_length);
}

int ReceiveFromClients(task::TaskImpl &task, uint32_t handle, uint64_t timeout_microseconds, task::ChannelReceipt &receipt)
{
    task::Channel *channel = ServedChannel(task, handle);

    if (channel == nullptr)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    BeginServing(*channel);

    return channel->ReceiveFrom(DeadlineTicks(timeout_microseconds), receipt);
}

int ConnectToChannel(task::TaskImpl &task, const char *name, uint32_t &handle, uint64_t &data_size)
{
    const minstd::optional<ChannelId> found = FindChannel(minstd::string_view(name));

    if (!found)
    {
        return CHANNEL_NOT_FOUND;
    }

    const ChannelId id = *found;

    if ((task.GrantedChannels().calls_ & CapabilityFor(id)) == 0)
    {
        return CHANNEL_NOT_PERMITTED;
    }

    minstd::unique_ptr<task::ChannelConnection> &connection = task.ConnectedChannels()[static_cast<uint32_t>(id)];

    if (!connection)
    {
        connection = make_dynamic_unique<task::ChannelConnection>(task.ProcessId(), task.Events(), CHANNEL_EVENT_BIT(static_cast<uint32_t>(id)));

        if (!connection)
        {
            return CHANNEL_NO_MEMORY;
        }

        channels[static_cast<uint32_t>(id)].Connect(*connection);
    }

    handle = static_cast<uint32_t>(id);
    data_size = channels[handle].DataSize();

    return CHANNEL_SUCCESS;
}

int CallOnChannel(task::TaskImpl &task, uint32_t handle, task::ChannelCall &call, uint64_t timeout_microseconds)
{
    if ((handle >= static_cast<uint32_t>(ChannelId::COUNT)) || !task.ConnectedChannels()[handle])
    {
        return CHANNEL_INVALID_HANDLE;
    }

    task::ChannelConnection &connection = *task.ConnectedChannels()[handle];
    const int result = channels[handle].CallAs<CallerMemory>(connection, call, DeadlineTicks(timeout_microseconds));

    connection.SetServerHung((result == CHANNEL_TIMED_OUT) && (timeout_microseconds >= CHANNEL_HUNG_US));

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
        task::Channel *served = ServedChannel(task, handle);

        if (served == nullptr)
        {
            return CHANNEL_INVALID_HANDLE;
        }

        return served->NotifyClient(client) ? CHANNEL_SUCCESS : CHANNEL_NO_CLIENT;
    }

    if ((handle >= static_cast<uint32_t>(ChannelId::COUNT)) || !task.ConnectedChannels()[handle])
    {
        return CHANNEL_INVALID_HANDLE;
    }

    if (!HasPacketRings(static_cast<ChannelId>(handle)))
    {
        return CHANNEL_NOT_PERMITTED;
    }

    if (channels[handle].Server() == 0)
    {
        return CHANNEL_NO_SERVER;
    }

    channels[handle].Signal();

    return CHANNEL_SUCCESS;
}

int MapChannelRings(task::TaskImpl &task, uint32_t handle, uint64_t &data)
{
    if ((handle >= static_cast<uint32_t>(ChannelId::COUNT)) || !task.ConnectedChannels()[handle])
    {
        return CHANNEL_INVALID_HANDLE;
    }

    const ChannelId id = static_cast<ChannelId>(handle);

    if (!HasPacketRings(id))
    {
        return CHANNEL_NOT_PERMITTED;
    }

    if (channel_memory[handle] == 0)
    {
        return CHANNEL_NO_MEMORY;
    }

    uint32_t holder = 0;

    if (!ring_clients[handle].compare_exchange_strong(holder, task.ProcessId(), minstd::memory_order_acq_rel))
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
            !space->MapPages(RingsWindow(id), channel_memory[handle] + CHANNEL_DATA_OFFSET + PACKET_RING_INDICES_OFFSET, RINGS_SIZE,
                             Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, MemoryAttribute::NORMAL))
        {
            ReleaseRings(handle, task.ProcessId());
            return CHANNEL_NO_MEMORY;
        }
    }

    data = ChannelWindow(id) + CHANNEL_DATA_OFFSET;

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
    if ((handle >= static_cast<uint32_t>(ChannelId::COUNT)) || !task.ConnectedChannels()[handle])
    {
        return CHANNEL_INVALID_HANDLE;
    }

    task::ChannelConnection &connection = *task.ConnectedChannels()[handle];

    if (!connection.ServerHung() && (ring_clients[handle].load(minstd::memory_order_acquire) != task.ProcessId()))
    {
        return CHANNEL_NOT_PERMITTED;
    }

    connection.SetServerHung(false);
    RestartServer(static_cast<ChannelId>(handle));

    return CHANNEL_SUCCESS;
}

int ReplyOnChannel(task::TaskImpl &task, uint32_t handle, uint64_t length, uint64_t data_length)
{
    task::Channel *channel = ServedChannel(task, handle);

    if (channel == nullptr)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    if ((length > CHANNEL_MESSAGE_MAX) || (data_length > CHANNEL_DATA_MAX))
    {
        return CHANNEL_TOO_LONG;
    }

    return channel->Reply(static_cast<size_t>(length), static_cast<size_t>(data_length));
}

int PostOnChannel(task::TaskImpl &task, uint32_t handle, const uint8_t *message, size_t length)
{
    if (ServedChannel(task, handle) == nullptr)
    {
        return CHANNEL_INVALID_HANDLE;
    }

    if (listeners[handle] == nullptr)
    {
        return CHANNEL_NO_LISTENER;
    }

    if (length > CHANNEL_POST_MAX)
    {
        return CHANNEL_TOO_LONG;
    }

    listeners[handle]->Posted(message, length);

    return CHANNEL_SUCCESS;
}

void CloseChannelAdmission(ChannelCapabilities capabilities, microseconds limit)
{
    const uint64_t until = task::KernelWaitPolicy::DeadlineAfter(limit);

    ForEachChannel(capabilities, [until](uint32_t id)
                   {
                       channels[id].CloseAdmission(until);
                       return true;
                   });
}

void CloseChannelAdmissionUntilServed(ChannelCapabilities capabilities, microseconds limit)
{
    const uint64_t until = task::KernelWaitPolicy::DeadlineAfter(limit);

    ForEachChannel(capabilities, [until](uint32_t id)
                   {
                       channels[id].CloseAdmissionUntilServed(until);
                       return true;
                   });
}

void ParkCallersWhenServerExits(ChannelCapabilities capabilities, microseconds limit)
{
    ForEachChannel(capabilities, [limit](uint32_t id)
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

void OpenChannelAdmission(ChannelCapabilities capabilities)
{
    ForEachChannel(capabilities, [](uint32_t id)
                   {
                       channels[id].OpenAdmission();
                       return true;
                   });
}

bool ChannelAdmissionClosed(ChannelCapabilities capabilities)
{
    return !ForEachChannel(capabilities, [](uint32_t id) { return !channels[id].AdmissionClosed(); });
}

bool PrepareChannels(task::TaskImpl &task)
{
    AddressSpace *space = task.UserAddressSpace();

    return (space != nullptr) && ForEachChannel(task.GrantedChannels().serves_, [space](uint32_t id)
                                                {
                                                    const ChannelId channel = static_cast<ChannelId>(id);
                                                    return space->PrepareTables(ChannelWindow(channel), MemorySize(channel));
                                                }) &&
           ForEachChannel(task.GrantedChannels().calls_, [space](uint32_t id)
                          {
                              const ChannelId channel = static_cast<ChannelId>(id);
                              return !HasPacketRings(channel) || space->PrepareTables(RingsWindow(channel), RINGS_SIZE);
                          });
}

int AwaitIdleChannels(task::TaskImpl &task)
{
    int result = CHANNEL_SUCCESS;

    ForEachChannel(task.GrantedChannels().serves_, [&task, &result](uint32_t id)
                   {
                       result = (ServedChannel(task, id) != nullptr) ? channels[id].AwaitIdle() : CHANNEL_NOT_SERVING;
                       return result == CHANNEL_SUCCESS;
                   });

    return result;
}

void SurrenderChannels(task::TaskImpl &task)
{
    ForEachChannel(task.GrantedChannels().serves_, [&task](uint32_t id)
                   {
                       if (ServedChannel(task, id) != nullptr)
                       {
                           task.UserAddressSpace()->UnmapPages(ChannelWindow(static_cast<ChannelId>(id)), MemorySize(static_cast<ChannelId>(id)));
                       }

                       return true;
                   });

    ForEachChannel(task.GrantedChannels().calls_, [&task](uint32_t id)
                   {
                       if (ring_clients[id].load(minstd::memory_order_acquire) == task.ProcessId())
                       {
                           task.UserAddressSpace()->UnmapPages(RingsWindow(static_cast<ChannelId>(id)), RINGS_SIZE);
                           ReleaseRings(id, task.ProcessId());
                       }

                       //  Now, not when it is reaped: a NIC's driver takes no new client before it hears that the old one has gone.

                       channels[id].Disconnect(minstd::move(task.ConnectedChannels()[id]));

                       return true;
                   });
}

//  call_graph stays as it is: the grants are the same.

bool RebindChannels(ChannelCapabilities capabilities, uint32_t from, uint32_t to)
{
    return ForEachChannel(capabilities, [from, to](uint32_t id) { return channels[id].Rebind(from, to); });
}

void NotifyChannelsReset(ChannelCapabilities capabilities)
{
    ForEachChannel(capabilities, [](uint32_t id)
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

    for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
    {
        const bool served = (process_id != 0) && (channels[id].Server() == process_id);

        if (served && HasPacketRings(static_cast<ChannelId>(id)))
        {
            ShowNoDriver(static_cast<ChannelId>(id));
        }

        UnbindServer(static_cast<ChannelId>(id), process_id);
        ReleaseRings(id, process_id);
        channels[id].Disconnect(minstd::move(task.ConnectedChannels()[id]));

        if (served && (listeners[id] != nullptr))
        {
            listeners[id]->Released();
        }
    }
}
