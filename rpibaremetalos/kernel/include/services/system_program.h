// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The EL0 programs that are part of the system, which the program manager runs (services/program_manager.h).  A DeviceDriver has a
//      device, or stands in for one in tests.  A Service has none, and only it may have a heap or rights to the system.
//
//  This is what the kernel knows of one before it has read its file, whose record (uapi/program_record.h) may ask for no more.
//      It never changes: what does is in the manager's slots.

#include <stdint.h>

#include <string_view>

#include "devices/user_device_registry.h"
#include "services/program_file.h"
#include "task/channel_registry.h"

//  Its names are literals, so each ends in a NUL.

struct ProgramDefinition
{
    minstd::string_view name_;
    minstd::string_view file_;                                  //  on the boot partition
    minstd::string_view bundled_;                               //  "bundle:<name>" for one that starts from the boot bundle, else empty
    ChannelSet serves_;
    ChannelSet calls_;
    unsigned long (*argument_)() = nullptr;                     //  null: 0
    bool (*start_at_boot_)() = nullptr;                         //  null: only when asked
    bool optional_ = false;                                     //  one from the boot bundle that the system can run without
    bool background_ = false;                                   //  nothing waits for it, so it gives way to what is waited for
};

class SystemProgram
{
public:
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

    unsigned long Argument() const
    {
        return (definition_.argument_ != nullptr) ? definition_.argument_() : 0;
    }

    bool StartsAtBoot() const
    {
        return (definition_.start_at_boot_ != nullptr) && definition_.start_at_boot_();
    }

    //  Above the default of 1, at which a task never earns the counter to preempt a busy one when its wait ends.

    virtual uint32_t Priority() const = 0;

    //  Has its device reset before each start, restarts and swaps included, on the manager's task.  May sleep.

    virtual bool HasReset() const
    {
        return false;
    }

    virtual void Reset() const
    {
    }

protected:
    constexpr bool Background() const
    {
        return definition_.background_;
    }

    constexpr SystemProgram(ProgramKind kind, const ProgramDefinition &definition, const ProgramLimits &most)
        : definition_(definition),
          expected_{.name_ = definition.name_, .kind_ = kind, .most_ = most}
    {
    }

    ~SystemProgram() = default;

private:
    const ProgramDefinition definition_;
    const ExpectedProgram expected_;
};

class DeviceDriver final : public SystemProgram
{
public:
    constexpr DeviceDriver(const ProgramDefinition &definition, const UserDeviceSet &devices, void (*reset)() = nullptr)
        : SystemProgram(ProgramKind::DRIVER, definition, {.devices_ = devices, .serves_ = definition.serves_, .calls_ = definition.calls_}),
          reset_(reset)
    {
    }

    //  Woken on the core of a busy service that calls it, it must win.  At the same priority they tie, and it waits for the tick.

    uint32_t Priority() const override
    {
        return Background() ? 1 : 4;
    }

    bool HasReset() const override
    {
        return reset_ != nullptr;
    }

    void Reset() const override
    {
        if (reset_ != nullptr)
        {
            reset_();
        }
    }

private:
    void (*const reset_)();
};

class Service final : public SystemProgram
{
public:
    constexpr Service(const ProgramDefinition &definition, uint64_t max_heap, const SystemGroups &system = {})
        : SystemProgram(ProgramKind::SERVICE, definition, {.serves_ = definition.serves_, .calls_ = definition.calls_, .max_heap_ = max_heap, .system_ = system})
    {
    }

    //  Nobody waits for one that serves no channel.

    uint32_t Priority() const override
    {
        return Serves() ? 3 : 1;
    }
};
