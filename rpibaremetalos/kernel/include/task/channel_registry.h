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
#include "uapi/wifi.h"

typedef enum class ChannelId : uint32_t
{
    TEST_ECHO = 0,
    HW_RNG,
    CONSOLE,
    SD_CARD,
    TEST_NIC,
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

constexpr minstd::string_view ChannelName(ChannelId id)
{
    switch (id)
    {
    case ChannelId::TEST_ECHO:
        return CHANNEL_NAME_TEST_ECHO;
    case ChannelId::HW_RNG:
        return CHANNEL_NAME_HW_RNG;
    case ChannelId::CONSOLE:
        return CHANNEL_NAME_CONSOLE;
    case ChannelId::SD_CARD:
        return CHANNEL_NAME_SD_CARD;
    case ChannelId::TEST_NIC:
        return CHANNEL_NAME_TEST_NIC;
    case ChannelId::WIFI:
        return CHANNEL_NAME_WIFI;
    case ChannelId::USB:
        return CHANNEL_NAME_USB;
    case ChannelId::FILESYSTEM:
        return CHANNEL_NAME_FILESYSTEM;
    case ChannelId::NETWORK:
        return CHANNEL_NAME_NETWORK;
    case ChannelId::COUNT:
        break;
    }

    return {};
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

//  Whether its data area holds packet rings (uapi/packet_ring.h), which one client may map.

constexpr bool HasPacketRings(ChannelId id)
{
    return (id == ChannelId::TEST_NIC) || (id == ChannelId::WIFI);
}

//  The bytes of bulk data a request or reply can carry beside its message: whole pages, at most CHANNEL_DATA_MAX.

constexpr size_t ChannelDataSize(ChannelId id)
{
    switch (id)
    {
    case ChannelId::TEST_ECHO:
        return 0x10000;

    case ChannelId::CONSOLE:
        return CONSOLE_DATA_SIZE;

    case ChannelId::SD_CARD:
        return SD_CARD_DATA_SIZE;

    case ChannelId::TEST_NIC:
    case ChannelId::WIFI:
        return PACKET_RING_DATA_SIZE;

    case ChannelId::USB:
        return USB_DATA_SIZE;

    case ChannelId::FILESYSTEM:
        return FILESYSTEM_DATA_SIZE;

    case ChannelId::NETWORK:
        return NETWORK_DATA_SIZE;

    default:
        return 0;
    }
}
