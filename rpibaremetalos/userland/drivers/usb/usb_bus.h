// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The devices on the bus: addresses, enumeration, hubs and their ports, and what each device said about itself.
//      The controller's side of every request is Dwc2Host.  Devices live in fixed slots, so a device's parent hub
//      stays where it is while others come and go.

#include <stdint.h>

#include "dwc2_host.h"
#include "usb.h"
#include "usb_descriptors.h"

struct UsbClassCode
{
    uint8_t class_;
    uint8_t subclass_;
    uint8_t protocol_;
};

struct UsbBusDevice
{
    bool present_;
    uint32_t generation_; //  new for every device enumerated, so a device in a reused slot is seen as new
    uint32_t address_;
    uint32_t speed_;   //  DWC2_SPEED_*
    int32_t parent_;   //  the hub's slot, or -1 on the root port
    uint32_t port_;    //  the parent hub's port; 0 on the root port
    uint32_t tier_;    //  hubs between it and the root port
    bool hub_;
    uint32_t hub_ports_;
    char port_path_[USB_PORT_PATH_LENGTH];
    UsbDeviceDescriptor descriptor_;
    UsbConfiguration configuration_;
};

class UsbBus
{
public:
    explicit UsbBus(Dwc2Host &host)
        : host_(host)
    {
    }

    //  The device the root port just reset, at 'speed': addressed, described, configured and logged, and if it is
    //      a hub, its ports powered.  A device that fails a step, or that this driver doesn't support, is logged and
    //      left unenumerated.

    void EnumerateRootPort(uint32_t speed)
    {
        Enumerate(speed, -1, 0);
    }

    //  Every device, after the root port disconnected.

    void ForgetAll();

    //  Every hub's ports, at most every HUB_POLL_MS: new devices enumerated, departed ones forgotten.

    void PollHubs();

    uint32_t DeviceCount() const;

    //  The slot of the present device at 'address', or -1.

    int32_t SlotOf(uint32_t address) const;

    //  Slots run from 0 to USB_MAX_DEVICES - 1; a slot is in use when its device is present_.

    const UsbBusDevice &Device(uint32_t slot) const
    {
        return devices_[slot];
    }

    //  The class a device is listed with: its own, or its first interface's when it leaves that to them.

    static UsbClassCode EffectiveClass(const UsbBusDevice &device);

private:
    Dwc2Host &host_;
    UsbBusDevice devices_[USB_MAX_DEVICES] = {};
    uint32_t next_address_ = 1;
    uint32_t next_generation_ = 1;
    uint64_t last_hub_poll_ = 0;
    uint8_t descriptor_bytes_[DWC2_CONTROL_DATA_SIZE] = {};

    void Enumerate(uint32_t speed, int32_t parent, uint32_t port);
    void InitializeHub(uint32_t slot);
    void PollHub(uint32_t slot);
    void ResetPortAndEnumerate(uint32_t hub, uint32_t port);
    void Forget(uint32_t slot);
    int32_t FreeSlot() const;
    int32_t ChildOn(uint32_t hub, uint32_t port) const;

    Dwc2Endpoint ControlEndpoint(const UsbBusDevice &device) const;

    //  An IN request into descriptor_bytes_: the bytes received, or 0 on a failure.

    uint32_t ControlIn(const Dwc2Endpoint &endpoint, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                       uint16_t length);
    bool ControlOut(const Dwc2Endpoint &endpoint, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index);

    void LogDevice(const UsbBusDevice &device) const;
    void LogAboutDevice(const char *before, const UsbBusDevice &device, const char *after) const;
};
