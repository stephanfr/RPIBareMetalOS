// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The channels there are (task/channels.h), each served by at most one driver process.  The system's own have a number that kernel code
//      calls them by.  Any other exists from when the record of a signed program first names it, to serve it or to call it, until the
//      next boot.  It can be used once the program that serves it has been registered (services/program_manager.h), which sets its
//      shape.  Pure, so the host tests compile it.

#include <stddef.h>
#include <stdint.h>

#include <optional>
#include <string_view>

#include "task/channel_set.h"
#include "uapi/channels.h"
#include "uapi/console.h"
#include "uapi/filesystem.h"
#include "uapi/hw_rng.h"
#include "uapi/network.h"
#include "uapi/packet_ring.h"
#include "uapi/sd_card.h"
#include "uapi/usb.h"
#include "uapi/video.h"
#include "uapi/wifi.h"

typedef enum class ChannelId : uint32_t
{
    HW_RNG,
    CONSOLE,
    VIDEO,
    SD_CARD,
    WIFI,
    USB,
    FILESYSTEM,
    NETWORK,

    SYSTEM_COUNT,                   //  from here on, those that the programs on the card name

    NONE = UINT32_MAX
} ChannelId;

struct ChannelShape
{
    size_t data_size_ = 0;          //  the bulk data a request or reply can carry beside its message: whole pages, at most CHANNEL_DATA_MAX
    bool packet_rings_ = false;     //  its data area holds packet rings (uapi/packet_ring.h), which one client may map

    constexpr bool operator==(const ChannelShape &) const = default;
};

constexpr ChannelShape PACKET_RINGS = {.data_size_ = PACKET_RING_DATA_SIZE, .packet_rings_ = true};

struct ChannelDefinition
{
    ChannelId id_;
    minstd::string_view name_;
    ChannelShape shape_;
};

constexpr ChannelDefinition SYSTEM_CHANNELS[] = {
    {.id_ = ChannelId::HW_RNG, .name_ = CHANNEL_NAME_HW_RNG, .shape_ = {}},
    {.id_ = ChannelId::CONSOLE, .name_ = CHANNEL_NAME_CONSOLE, .shape_ = {.data_size_ = CONSOLE_DATA_SIZE}},
    {.id_ = ChannelId::VIDEO, .name_ = CHANNEL_NAME_VIDEO, .shape_ = {.data_size_ = VIDEO_DATA_SIZE}},
    {.id_ = ChannelId::SD_CARD, .name_ = CHANNEL_NAME_SD_CARD, .shape_ = {.data_size_ = SD_CARD_DATA_SIZE}},
    {.id_ = ChannelId::WIFI, .name_ = CHANNEL_NAME_WIFI, .shape_ = PACKET_RINGS},
    {.id_ = ChannelId::USB, .name_ = CHANNEL_NAME_USB, .shape_ = {.data_size_ = USB_DATA_SIZE}},
    {.id_ = ChannelId::FILESYSTEM, .name_ = CHANNEL_NAME_FILESYSTEM, .shape_ = {.data_size_ = FILESYSTEM_DATA_SIZE}},
    {.id_ = ChannelId::NETWORK, .name_ = CHANNEL_NAME_NETWORK, .shape_ = {.data_size_ = NETWORK_DATA_SIZE}},
};

constexpr bool IsSystemChannel(ChannelId id)
{
    return id < ChannelId::SYSTEM_COUNT;
}

constexpr bool IsChannelDataSize(uint64_t size)
{
    return (size <= CHANNEL_DATA_MAX) && ((size % CHANNEL_CONTROL_SIZE) == 0);
}

constexpr bool SystemChannelsAreValid()
{
    uint32_t next = 0;

    for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
    {
        if ((static_cast<uint32_t>(channel.id_) != next++) || !IsChannelDataSize(channel.shape_.data_size_))
        {
            return false;
        }
    }

    return next == static_cast<uint32_t>(ChannelId::SYSTEM_COUNT);
}

static_assert(SystemChannelsAreValid(), "a definition per channel, in ChannelId's order, with a data area of whole pages, at most CHANNEL_DATA_MAX");

minstd::optional<ChannelId> FindChannel(minstd::string_view name);

//  As FindChannel(), but adds one that isn't known yet: only for a name from a signed record.  Empty without the memory for it.

minstd::optional<ChannelId> FindOrAddChannel(minstd::string_view name);

//  How many ids there are, the system's included: each below this one.

uint32_t ChannelCount();

//  Empty for an id that no channel has.

minstd::string_view ChannelName(ChannelId id);

//  Empty until it is set, which is done once, and never for a channel of the system's.

minstd::optional<ChannelShape> ShapeOfChannel(ChannelId id);
void SetChannelShape(ChannelId id, const ChannelShape &shape);

//  None as long as the channel has no shape.

bool HasPacketRings(ChannelId id);
size_t ChannelDataSize(ChannelId id);
