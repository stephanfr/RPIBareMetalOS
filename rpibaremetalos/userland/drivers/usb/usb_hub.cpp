// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "usb_hub.h"

namespace
{
    constexpr uint16_t PORT_CONNECTION = 1u << 0;
    constexpr uint16_t PORT_ENABLE = 1u << 1;
    constexpr uint16_t PORT_OVER_CURRENT = 1u << 3;
    constexpr uint16_t PORT_RESET = 1u << 4;
    constexpr uint16_t PORT_POWER = 1u << 8;
    constexpr uint16_t PORT_LOW_SPEED = 1u << 9;
    constexpr uint16_t PORT_HIGH_SPEED = 1u << 10;

    constexpr uint16_t C_PORT_CONNECTION = 1u << 0;
    constexpr uint16_t C_PORT_ENABLE = 1u << 1;
    constexpr uint16_t C_PORT_SUSPEND = 1u << 2;
    constexpr uint16_t C_PORT_OVER_CURRENT = 1u << 3;
    constexpr uint16_t C_PORT_RESET = 1u << 4;

    constexpr uint32_t POWER_ON_TO_GOOD_UNIT_MS = 2;
} // namespace

UsbHubDescriptor ParseHubDescriptor(const uint8_t *bytes, uint32_t length)
{
    UsbHubDescriptor descriptor{};

    if ((length < USB_HUB_DESCRIPTOR_MIN_LENGTH) || (bytes[0] < USB_HUB_DESCRIPTOR_MIN_LENGTH) || (bytes[1] != USB_DESCRIPTOR_HUB) ||
        (bytes[2] == 0))
    {
        return descriptor;
    }

    descriptor.ports_ = (bytes[2] > USB_HUB_MAX_PORTS) ? USB_HUB_MAX_PORTS : bytes[2];
    descriptor.power_on_to_good_ms_ = bytes[5] * POWER_ON_TO_GOOD_UNIT_MS;
    descriptor.valid_ = true;

    return descriptor;
}

UsbHubPortStatus DecodeHubPortStatus(const uint8_t *bytes, uint32_t length)
{
    UsbHubPortStatus status{};

    if (length < USB_HUB_PORT_STATUS_LENGTH)
    {
        return status;
    }

    const uint16_t port = static_cast<uint16_t>(bytes[0] | (bytes[1] << 8));
    const uint16_t change = static_cast<uint16_t>(bytes[2] | (bytes[3] << 8));

    status.valid_ = true;
    status.connected_ = (port & PORT_CONNECTION) != 0;
    status.enabled_ = (port & PORT_ENABLE) != 0;
    status.over_current_ = (port & PORT_OVER_CURRENT) != 0;
    status.resetting_ = (port & PORT_RESET) != 0;
    status.powered_ = (port & PORT_POWER) != 0;
    status.speed_ = ((port & PORT_LOW_SPEED) != 0)    ? USB_HUB_SPEED_LOW
                    : ((port & PORT_HIGH_SPEED) != 0) ? USB_HUB_SPEED_HIGH
                                                      : USB_HUB_SPEED_FULL;
    status.connection_changed_ = (change & C_PORT_CONNECTION) != 0;
    status.enable_changed_ = (change & C_PORT_ENABLE) != 0;
    status.suspend_changed_ = (change & C_PORT_SUSPEND) != 0;
    status.over_current_changed_ = (change & C_PORT_OVER_CURRENT) != 0;
    status.reset_changed_ = (change & C_PORT_RESET) != 0;

    return status;
}

bool UsbSpeedSupported(uint32_t device_speed, bool behind_hub, uint32_t parent_hub_speed)
{
    switch (device_speed)
    {
    case USB_HUB_SPEED_HIGH:
        return true;

    case USB_HUB_SPEED_FULL:
        return !behind_hub || (parent_hub_speed != USB_HUB_SPEED_HIGH);

    default:
        return false;
    }
}

bool UsbPortPath(const char *parent, uint32_t port, char *path, uint32_t capacity)
{
    uint32_t length = 0;

    if (parent == nullptr)
    {
        if (capacity < 2)
        {
            return false;
        }

        path[0] = '1';
        path[1] = 0;

        return true;
    }

    while ((parent[length] != 0) && (length < capacity))
    {
        path[length] = parent[length];
        length++;
    }

    char digits[10];
    uint32_t count = 0;

    do
    {
        digits[count++] = static_cast<char>('0' + (port % 10));
        port /= 10;
    } while (port != 0);

    if (length + 1 + count + 1 > capacity)
    {
        return false;
    }

    path[length++] = '.';

    while (count > 0)
    {
        path[length++] = digits[--count];
    }

    path[length] = 0;

    return true;
}
