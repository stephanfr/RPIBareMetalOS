// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The hub class: its descriptor, its ports' status, and which device speeds this driver supports where.  Pure, so
//      the host tests compile it as it is.

#include <stdint.h>

#define USB_CLASS_HUB                   0x09
#define USB_DESCRIPTOR_HUB              0x29
#define USB_HUB_DESCRIPTOR_MIN_LENGTH   7
#define USB_HUB_PORT_STATUS_LENGTH      4
#define USB_HUB_MAX_PORTS               15
#define USB_HUB_MAX_TIERS               5

//  Hub class feature selectors (SET_FEATURE / CLEAR_FEATURE to a port).

#define USB_HUB_PORT_RESET              4
#define USB_HUB_PORT_POWER              8
#define USB_HUB_C_PORT_CONNECTION       16
#define USB_HUB_C_PORT_ENABLE           17
#define USB_HUB_C_PORT_SUSPEND          18
#define USB_HUB_C_PORT_OVER_CURRENT     19
#define USB_HUB_C_PORT_RESET            20

//  Device speeds, as the DWC2 reports them in HPRT.SPD.

#define USB_HUB_SPEED_HIGH              0
#define USB_HUB_SPEED_FULL              1
#define USB_HUB_SPEED_LOW               2

struct UsbHubDescriptor
{
    bool valid_;
    uint32_t ports_;             //  1 to USB_HUB_MAX_PORTS
    uint32_t power_on_to_good_ms_;
};

//  A port's GET_STATUS reply: wPortStatus, then wPortChange.

struct UsbHubPortStatus
{
    bool valid_;
    bool connected_;
    bool enabled_;
    bool over_current_;
    bool resetting_;
    bool powered_;
    uint32_t speed_; //  USB_HUB_SPEED_*, meaningful while connected
    bool connection_changed_;
    bool enable_changed_;
    bool suspend_changed_;
    bool over_current_changed_;
    bool reset_changed_;
};

//  Not valid_ when the bytes are not a hub descriptor or name no ports; more than USB_HUB_MAX_PORTS are capped.

UsbHubDescriptor ParseHubDescriptor(const uint8_t *bytes, uint32_t length);

UsbHubPortStatus DecodeHubPortStatus(const uint8_t *bytes, uint32_t length);

//  Split transactions are not supported (USB_PLAN U-D7).  A high-speed device is supported anywhere.  A full-speed
//      device is supported on the root port or behind a full-speed hub, which need no splits, and never behind a
//      high-speed hub.  A low-speed device is never supported.

bool UsbSpeedSupported(uint32_t device_speed, bool behind_hub, uint32_t parent_hub_speed);

//  "1" for the root port, or 'parent' with ".port" appended; false when the result would not fit 'capacity' bytes
//      with its terminator.

bool UsbPortPath(const char *parent, uint32_t port, char *path, uint32_t capacity);
