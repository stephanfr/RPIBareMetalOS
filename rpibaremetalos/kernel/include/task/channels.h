// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The kernel's channels to driver processes, and the driver's side of them: the system calls of uapi/channels.h.

#include <stdint.h>

#include <array>
#include <bytes>
#include <memory>

#include "task/basic_channel.h"
#include "task/basic_event_set.h"
#include "task/channel_registry.h"
#include "task/grant_table.h"
#include "task/wait_queue.h"

namespace task
{
    class TaskImpl;

    using Channel = BasicChannel<KernelWaitPolicy>;

    //  A task's, by its handles: empty where it isn't connected.

    using ChannelConnections = minstd::array<minstd::unique_ptr<ChannelConnection>, GrantTable::MAX_CHANNELS>;

    //  A task's pending events.  They also end its receives with CHANNEL_EVENT, on whatever channels it serves.

    class ProcessEvents final : public ChannelEventSink
    {
    public:
        explicit ProcessEvents(const uint32_t &process_id)
            : process_id_(process_id)
        {
        }

        void Raise(uint64_t events) override;

        //  As BasicEventSet's.

        int Wait(uint64_t deadline_ticks, uint64_t &events);
        uint64_t Take();

    private:
        const uint32_t &process_id_;
        BasicEventSet<KernelWaitPolicy> events_;
    };

    //  The kernel side of a channel whose driver posts to it, or that has to know when its driver is gone.

    class ChannelListener
    {
    public:
        //  A driver's sc_ChannelPost, run in that system call: task context, never more than one at a time.  The
        //      message is the kernel's copy, but its content is the driver's.

        virtual void Posted(const uint8_t *message, size_t length) = 0;

        //  The driver's process is gone and the channel unserved, on the reaper; or, on the program manager, it has handed
        //      over and its device is about to be reset.

        virtual void Released() {}

    protected:
        ~ChannelListener() = default;
    };
}

//  Gives every channel of the system's its memory: the control page and its data area.  Once, at boot, before any driver runs.

void InitializeChannels();

//  So that the kernel has its own side of every channel that a signed record has named.  Before a process gets a grant made from such a record, and
//      false if there is no memory for that.

bool MakeChannelStates();

//  Gives one that a record has named its shape and its memory, after which it can be served and called.  False if it has a shape already, or there is no
//      memory.  One caller at a time.

bool AddChannel(ChannelId id, const ChannelShape &shape);

//  For kernel callers: Call() fails with CHANNEL_NO_SERVER while no driver serves the channel.

task::Channel &GetChannel(ChannelId id);

//  At boot, before the channel's driver starts.  A channel without one refuses posts.

void SetChannelListener(ChannelId id, task::ChannelListener *listener);

//  The channel that the handle of 'task' stands for, if it serves that now.

minstd::optional<ChannelId> ServedChannel(const task::TaskImpl &task, uint32_t handle);

ChannelSet ChannelsServedBy(uint32_t process_id);

//  The system calls, for 'task', the caller.  CHANNEL_* results.

int OpenChannel(task::TaskImpl &task, const char *name, uint32_t &handle, uint64_t &memory, uint64_t &data_size);
int ReceiveOnChannel(task::TaskImpl &task, uint32_t handle, uint64_t timeout_microseconds, size_t &data_length);
int ReceiveFromClients(task::TaskImpl &task, uint32_t handle, uint64_t timeout_microseconds, task::ChannelReceipt &receipt);
int ReplyOnChannel(task::TaskImpl &task, uint32_t handle, uint64_t length, uint64_t data_length);
int ReadClientScopes(task::TaskImpl &task, uint32_t handle, uint32_t client, minstd::byte_region scopes, size_t &length);
int PostOnChannel(task::TaskImpl &task, uint32_t handle, const uint8_t *message, size_t length);

int ConnectToChannel(task::TaskImpl &task, const char *name, uint32_t &handle, uint64_t &data_size);

//  The addresses in 'call' are the caller's own.

int CallOnChannel(task::TaskImpl &task, uint32_t handle, task::ChannelCall &call, uint64_t timeout_microseconds);

//  See uapi/channels.h.

int NotifyOnChannel(task::TaskImpl &task, uint32_t handle, uint32_t client);
int MapChannelRings(task::TaskImpl &task, uint32_t handle, uint64_t &data);
int WaitForEvents(task::TaskImpl &task, uint64_t timeout_microseconds, uint64_t &events);

//  For what the kernel itself tells a program.  Nothing happens if it has gone.

void RaiseProcessEvents(const UUID &task_id, uint64_t events);

//  Whether a process has the channel's packet rings mapped, which it has until it is released, after it exits.

bool RingsTaken(ChannelId id);

//  Restarts the channel's driver if the task was granted that, and its last call timed out after CHANNEL_HUNG_US or more or it has
//      the channel's rings.

int RestartHungServer(task::TaskImpl &task, uint32_t handle);

//  The channel half of a driver swap (services/program_manager.h), for every channel in 'channels', or that the task may
//      serve.  See BasicChannel for admission.  Prepare, on the new process, allocates what opening its channels, and
//      mapping rings, will need.  Surrender, on the old one, unmaps them all and ends its connections as a client.  Rebind
//      gives them to the new one, 'successor'; false if a channel wasn't the old one's or was in use, or
//      if the new one would call itself, which ServerWouldCallItself() tells beforehand.

void CloseChannelAdmission(const ChannelSet &channels, microseconds limit);
void CloseChannelAdmissionUntilServed(const ChannelSet &channels, microseconds limit);
void ParkCallersWhenServerExits(const ChannelSet &channels, microseconds limit);
void OpenChannelAdmission(const ChannelSet &channels);
bool ChannelAdmissionClosed(const ChannelSet &channels);

bool PrepareChannels(task::TaskImpl &task);
int AwaitIdleChannels(task::TaskImpl &task);
void SurrenderChannels(task::TaskImpl &task);
bool ServerWouldCallItself(const ChannelSet &served, const ChannelSet &calls);
bool RebindChannels(const ChannelSet &channels, uint32_t from, const task::TaskImpl &successor);

//  Tells the channels' listeners that what they knew of the driver no longer holds: ChannelListener::Released().

void NotifyChannelsReset(const ChannelSet &channels);

//  'process_id' is exiting, or about to be killed: callers of the channels it serves wait for its successor, if
//      ParkCallersWhenServerExits() said that they should.

void NotifyChannelServerExiting(uint32_t process_id);

//  Unbinds every channel 'task' serves, failing the calls it held, and tells the drivers it called that it is gone.  Only
//      once its address space is gone.

void ReleaseChannels(task::TaskImpl &task);
