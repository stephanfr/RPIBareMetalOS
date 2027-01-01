// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The kernel's channels, each served by at most one driver process (task/channels.h).

#include <stddef.h>
#include <stdint.h>

#include <optional>
#include <string_view>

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
#ifdef WITH_TESTS
    TEST_ECHO,
    TEST_NIC,
#endif
    HW_RNG,
    CONSOLE,
    VIDEO,
    SD_CARD,
    WIFI,
    USB,
    FILESYSTEM,
    NETWORK,

    COUNT
} ChannelId;

//  A bit per ChannelId.

using ChannelCapabilities = uint32_t;

static_assert(static_cast<uint32_t>(ChannelId::COUNT) <= 32, "one capability bit per channel");

constexpr ChannelCapabilities NO_CHANNEL_CAPABILITIES = 0;

constexpr ChannelCapabilities CapabilityFor(ChannelId id)
{
    return ChannelCapabilities{1} << static_cast<uint32_t>(id);
}

struct ChannelDefinition
{
    ChannelId id_;
    minstd::string_view name_;
    size_t data_size_ = 0;          //  the bulk data a request or reply can carry beside its message: whole pages, at most CHANNEL_DATA_MAX
    bool packet_rings_ = false;     //  its data area holds packet rings (uapi/packet_ring.h), which one client may map
};

constexpr ChannelDefinition CHANNELS[] = {
#ifdef WITH_TESTS
    {.id_ = ChannelId::TEST_ECHO, .name_ = CHANNEL_NAME_TEST_ECHO, .data_size_ = 0x10000},
    {.id_ = ChannelId::TEST_NIC, .name_ = CHANNEL_NAME_TEST_NIC, .data_size_ = PACKET_RING_DATA_SIZE, .packet_rings_ = true},
#endif
    {.id_ = ChannelId::HW_RNG, .name_ = CHANNEL_NAME_HW_RNG},
    {.id_ = ChannelId::CONSOLE, .name_ = CHANNEL_NAME_CONSOLE, .data_size_ = CONSOLE_DATA_SIZE},
    {.id_ = ChannelId::VIDEO, .name_ = CHANNEL_NAME_VIDEO, .data_size_ = VIDEO_DATA_SIZE},
    {.id_ = ChannelId::SD_CARD, .name_ = CHANNEL_NAME_SD_CARD, .data_size_ = SD_CARD_DATA_SIZE},
    {.id_ = ChannelId::WIFI, .name_ = CHANNEL_NAME_WIFI, .data_size_ = PACKET_RING_DATA_SIZE, .packet_rings_ = true},
    {.id_ = ChannelId::USB, .name_ = CHANNEL_NAME_USB, .data_size_ = USB_DATA_SIZE},
    {.id_ = ChannelId::FILESYSTEM, .name_ = CHANNEL_NAME_FILESYSTEM, .data_size_ = FILESYSTEM_DATA_SIZE},
    {.id_ = ChannelId::NETWORK, .name_ = CHANNEL_NAME_NETWORK, .data_size_ = NETWORK_DATA_SIZE},
};

constexpr bool ChannelsAreInOrder()
{
    uint32_t next = 0;

    for (const ChannelDefinition &channel : CHANNELS)
    {
        if (static_cast<uint32_t>(channel.id_) != next++)
        {
            return false;
        }
    }

    return next == static_cast<uint32_t>(ChannelId::COUNT);
}

static_assert(ChannelsAreInOrder(), "a definition per channel, in ChannelId's order");

constexpr minstd::string_view ChannelName(ChannelId id)
{
    return (id < ChannelId::COUNT) ? CHANNELS[static_cast<uint32_t>(id)].name_ : minstd::string_view();
}

constexpr minstd::optional<ChannelId> FindChannel(minstd::string_view name)
{
    for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
    {
        if (ChannelName(static_cast<ChannelId>(id)) == name)
        {
            return static_cast<ChannelId>(id);
        }
    }

    return minstd::nullopt;
}

//  What a service task may do with channels.  Set before it reaches EL0, held until it exits.

struct ChannelGrants
{
    ChannelCapabilities serves_ = NO_CHANNEL_CAPABILITIES;
    ChannelCapabilities calls_ = NO_CHANNEL_CAPABILITIES;

    constexpr bool Any() const
    {
        return (serves_ | calls_) != NO_CHANNEL_CAPABILITIES;
    }
};

constexpr bool HasPacketRings(ChannelId id)
{
    return (id < ChannelId::COUNT) && CHANNELS[static_cast<uint32_t>(id)].packet_rings_;
}

constexpr size_t ChannelDataSize(ChannelId id)
{
    return (id < ChannelId::COUNT) ? CHANNELS[static_cast<uint32_t>(id)].data_size_ : 0;
}
