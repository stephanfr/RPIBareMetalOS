// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  A driver or service as the program manager knows it (services/program_manager.h).  The system's own are known before their files are read,
//      whose records (uapi/program_record.h) may ask for no more than is said here.  Any other is made from its file, when that is found on
//      the card.  It never changes: what does is in the manager's slots.

#include <stdint.h>

#include <string_view>

#include "devices/user_device_registry.h"
#include "services/program_file.h"
#include "task/channel_registry.h"

//  Above the default of 1, at which a task never earns the counter to preempt a busy one when its wait ends.  A driver woken on the core of a
//      busy service that calls it must win: at the same priority they tie, and it waits for the tick.  The program manager is above both, as
//      every caller of a program waits for it during a swap or restart, and a driver and a service that keep each other busy can hold a core for
//      hundreds of milliseconds.

constexpr uint32_t SERVICE_PRIORITY = 3;
constexpr uint32_t DRIVER_PRIORITY = SERVICE_PRIORITY + 1;
constexpr uint32_t PROGRAM_MANAGER_PRIORITY = DRIVER_PRIORITY + 1;

//  Each text ends in a NUL, and lasts as long as the system.

struct ProgramDefinition
{
    minstd::string_view name_;
    minstd::string_view file_;                                  //  on the boot partition
    minstd::string_view bundled_;                               //  "bundle:<name>" for one that starts from the boot bundle, else empty
    unsigned long (*argument_)() = nullptr;                     //  null: what its device says, or 0
    bool at_boot_ = false;                                      //  if this board has its device; else only when asked
    bool optional_ = false;                                     //  one from the boot bundle that the system can run without
    bool background_ = false;                                   //  nothing waits for it, so it gives way to what is waited for
};

class SystemProgram
{
public:
    constexpr SystemProgram(ProgramKind kind, const ProgramDefinition &definition, const ProgramLimits &most)
        : definition_(definition),
          expected_{.name_ = definition.name_, .kind_ = kind, .most_ = most}
    {
    }

    SystemProgram(const SystemProgram &) = delete;
    SystemProgram &operator=(const SystemProgram &) = delete;

    constexpr minstd::string_view Name() const
    {
        return expected_.name_;
    }

    //  The manager tells programs apart by its address.

    constexpr const ExpectedProgram &Expected() const
    {
        return expected_;
    }

    constexpr ProgramKind Kind() const
    {
        return expected_.kind_;
    }

    //  What its callers wait for when it isn't running.  What a process of it may serve and call is in that one's GrantTable.

    constexpr const ChannelSet &Served() const
    {
        return expected_.most_.serves_;
    }

    constexpr const ChannelSet &Called() const
    {
        return expected_.most_.calls_;
    }

    constexpr const UserDeviceSet &Devices() const
    {
        return expected_.most_.devices_;
    }

    constexpr bool Serves() const
    {
        return !Served().Empty();
    }

    constexpr bool OnTheCard() const
    {
        return definition_.bundled_.empty();
    }

    //  The system halts without it.

    constexpr bool Required() const
    {
        return !OnTheCard() && !definition_.optional_;
    }

    constexpr minstd::string_view CardFile() const
    {
        return definition_.file_;
    }

    constexpr minstd::string_view StartFile() const
    {
        return OnTheCard() ? definition_.file_ : definition_.bundled_;
    }

    unsigned long Argument() const;

    //  False if this board lacks a device of its.

    bool DevicesPresent() const;

    bool StartsAtBoot() const
    {
        return definition_.at_boot_ && DevicesPresent();
    }

    //  Nobody waits for a service without a channel.

    constexpr uint32_t Priority() const
    {
        if (definition_.background_)
        {
            return 1;
        }

        return (Kind() == ProgramKind::DRIVER) ? DRIVER_PRIORITY : (Serves() ? SERVICE_PRIORITY : 1);
    }

    //  Of its devices, before each start, restarts and swaps included, on the manager's task.  May sleep.

    bool HasReset() const;
    void Reset() const;

private:
    const ProgramDefinition definition_;
    const ExpectedProgram expected_;
};

//  The system's own.

struct DeviceDriver final : SystemProgram
{
    constexpr DeviceDriver(const ProgramDefinition &definition, UserDeviceId device, ChannelId serves)
        : SystemProgram(ProgramKind::DRIVER, definition, {.devices_ = device, .serves_ = serves})
    {
    }
};

struct Service final : SystemProgram
{
    constexpr Service(const ProgramDefinition &definition, const ChannelSet &serves, const ChannelSet &calls, uint64_t max_heap, const SystemGroups &system = {})
        : SystemProgram(ProgramKind::SERVICE, definition, {.serves_ = serves, .calls_ = calls, .max_heap_ = max_heap, .system_ = system})
    {
    }
};
