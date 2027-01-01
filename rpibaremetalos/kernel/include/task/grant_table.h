// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What one process may use, made from its signed file before its first instruction and never changed after.  A system call gets its
//      device or channel only from here, by the handle the program gives: its own number for the grant, which means nothing in
//      another program's table.  Pure, so the host tests compile it.
//
//      const minstd::optional<ChannelGrant> grant = task.Grants().Channel(handle);

#include <stddef.h>
#include <stdint.h>

#include <inplace_vector>
#include <optional>

#include "devices/user_device_registry.h"
#include "task/channel_registry.h"
#include "task/system_groups.h"
#include "uapi/channels.h"
#include "uapi/user_address_space.h"

struct ChannelGrant
{
    ChannelId channel_;
    bool serves_ = false;               //  else it calls the channel
    bool rings_ = false;                //  may map the channel's packet rings, and signal its server
    bool restart_server_ = false;

    constexpr bool operator==(const ChannelGrant &) const = default;
};

//  Of a channel it calls.

constexpr bool MayUseRings(const ChannelGrant &grant)
{
    return grant.rings_ && HasPacketRings(grant.channel_);
}

class GrantTable
{
public:
    static constexpr size_t MAX_CHANNELS = PROGRAM_MAX_CHANNELS;
    static constexpr size_t MAX_DEVICES = S_USER_DEVICE_SIZE / S_USER_DEVICE_SLOT;

    static_assert(MAX_CHANNELS * S_USER_CHANNEL_SLOT <= S_USER_CHANNEL_SIZE, "a window for each of a program's channels");

    using ChannelGrants = minstd::inplace_vector<ChannelGrant, MAX_CHANNELS>;
    using DeviceGrants = minstd::inplace_vector<UserDeviceId, MAX_DEVICES>;

    //  As many of 'grants' as it has room for.

    template <typename... Grants>
    static constexpr GrantTable Of(const Grants &...grants)
    {
        GrantTable table;

        (static_cast<void>(table.Add(grants)), ...);

        return table;
    }

    //  False if the table is full.  Another grant to serve, or to call, the same channel adds what it allows to the first.

    constexpr bool Add(const ChannelGrant &grant)
    {
        for (size_t i = 0; i < channels_.size(); i++)
        {
            ChannelGrant &held = channels_[i];

            if ((held.channel_ == grant.channel_) && (held.serves_ == grant.serves_))
            {
                held.rings_ |= grant.rings_;
                held.restart_server_ |= grant.restart_server_;
                return true;
            }
        }

        if (channels_.size() == MAX_CHANNELS)
        {
            return false;
        }

        channels_.push_back(grant);
        (grant.serves_ ? served_ : called_).Add(grant.channel_);

        return true;
    }

    constexpr bool Add(UserDeviceId device)
    {
        if (HandleOf(device))
        {
            return true;
        }

        if (devices_.size() == MAX_DEVICES)
        {
            return false;
        }

        devices_.push_back(device);

        return true;
    }

    constexpr void Add(SystemGroup group)
    {
        system_.Add(group);
    }

    //  The grant that the program's handle stands for.

    constexpr minstd::optional<ChannelGrant> Channel(uint32_t handle) const
    {
        return (handle < channels_.size()) ? minstd::optional<ChannelGrant>(channels_[handle]) : minstd::nullopt;
    }

    constexpr minstd::optional<UserDeviceId> Device(uint32_t handle) const
    {
        return (handle < devices_.size()) ? minstd::optional<UserDeviceId>(devices_[handle]) : minstd::nullopt;
    }

    constexpr minstd::optional<uint32_t> HandleToServe(ChannelId channel) const
    {
        return HandleOf(channel, true);
    }

    constexpr minstd::optional<uint32_t> HandleToCall(ChannelId channel) const
    {
        return HandleOf(channel, false);
    }

    constexpr minstd::optional<uint32_t> HandleOf(UserDeviceId device) const
    {
        for (uint32_t handle = 0; handle < devices_.size(); handle++)
        {
            if (devices_[handle] == device)
            {
                return handle;
            }
        }

        return minstd::nullopt;
    }

    constexpr bool Allows(SystemGroup group) const
    {
        return system_.Contains(group);
    }

    //  Each in the order of its handles.

    constexpr const ChannelGrants &Channels() const
    {
        return channels_;
    }

    constexpr const DeviceGrants &Devices() const
    {
        return devices_;
    }

    constexpr const SystemGroups &System() const
    {
        return system_;
    }

    constexpr const ChannelSet &Served() const
    {
        return served_;
    }

    constexpr const ChannelSet &Called() const
    {
        return called_;
    }

    //  Whether a program with these grants can take the place of one that serves 'channels' and has 'devices' open.

    constexpr bool Covers(const ChannelSet &channels, const UserDeviceSet &devices) const
    {
        return served_.Contains(channels) && devices.ForEach([this](UserDeviceId device) { return HandleOf(device).has_value(); });
    }

private:
    ChannelGrants channels_;
    DeviceGrants devices_;
    SystemGroups system_;
    ChannelSet served_;
    ChannelSet called_;

    constexpr minstd::optional<uint32_t> HandleOf(ChannelId channel, bool serves) const
    {
        for (uint32_t handle = 0; handle < channels_.size(); handle++)
        {
            if ((channels_[handle].channel_ == channel) && (channels_[handle].serves_ == serves))
            {
                return handle;
            }
        }

        return minstd::nullopt;
    }
};
