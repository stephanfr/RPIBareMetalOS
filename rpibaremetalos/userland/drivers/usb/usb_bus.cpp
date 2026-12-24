// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "usb_bus.h"

#include "system_calls.h"
#include "usb_hub.h"

static_assert((DWC2_SPEED_HIGH == USB_HUB_SPEED_HIGH) && (DWC2_SPEED_FULL == USB_HUB_SPEED_FULL) && (DWC2_SPEED_LOW == USB_HUB_SPEED_LOW),
              "a hub port's speed and the root port's share one encoding");

namespace
{
    constexpr uint8_t REQUEST_TYPE_IN = 0x80;
    constexpr uint8_t REQUEST_TYPE_OUT = 0x00;
    constexpr uint8_t REQUEST_TYPE_CLASS_DEVICE_IN = 0xA0;
    constexpr uint8_t REQUEST_TYPE_CLASS_OTHER_IN = 0xA3;
    constexpr uint8_t REQUEST_TYPE_CLASS_OTHER_OUT = 0x23;

    constexpr uint8_t REQUEST_GET_STATUS = 0;
    constexpr uint8_t REQUEST_CLEAR_FEATURE = 1;
    constexpr uint8_t REQUEST_SET_FEATURE = 3;
    constexpr uint8_t REQUEST_SET_ADDRESS = 5;
    constexpr uint8_t REQUEST_GET_DESCRIPTOR = 6;
    constexpr uint8_t REQUEST_SET_CONFIGURATION = 9;

    constexpr uint16_t DESCRIPTOR_DEVICE = USB_DESCRIPTOR_DEVICE << 8;
    constexpr uint16_t DESCRIPTOR_CONFIGURATION = USB_DESCRIPTOR_CONFIGURATION << 8;
    constexpr uint16_t DESCRIPTOR_HUB = USB_DESCRIPTOR_HUB << 8;
    constexpr uint16_t HUB_DESCRIPTOR_REQUEST_LENGTH = 16;

    constexpr uint32_t CONTROL_MAX_PACKET_HIGH_SPEED = 64;
    constexpr uint32_t CONTROL_MAX_PACKET_FULL_SPEED = 8;
    constexpr uint32_t FIRST_DESCRIPTOR_LENGTH = 8;
    constexpr uint32_t MAX_ADDRESS = 127;

    constexpr uint32_t SET_ADDRESS_RECOVERY_MS = 2;
    constexpr uint32_t HUB_POLL_MS = 250;
    constexpr uint32_t PORT_DEBOUNCE_MS = 100;
    constexpr uint32_t PORT_RESET_TIMEOUT_MS = 500;
    constexpr uint32_t PORT_RESET_POLL_MS = 10;
    constexpr uint32_t PORT_RECOVERY_MS = 10;

    //  The Pi 3B+'s onboard Ethernet, a LAN7800 behind its hubs: enumerated, so its address is known, but left for a
    //      driver this plan doesn't write.

    constexpr uint16_t ETHERNET_VENDOR_ID = 0x0424;
    constexpr uint16_t ETHERNET_PRODUCT_ID = 0x7800;

    uint64_t Ticks()
    {
        uint64_t ticks;

        __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));

        return ticks;
    }

    uint64_t TicksPerMillisecond()
    {
        uint64_t frequency;

        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

        return (frequency >= 1000) ? frequency / 1000 : 1;
    }

    void SleepMs(uint32_t milliseconds)
    {
        sc_Sleep(static_cast<uint64_t>(milliseconds) * 1000);
    }

    char *AppendText(char *next, const char *text)
    {
        while (*text != 0)
        {
            *next++ = *text++;
        }

        return next;
    }

    char *AppendHex(char *next, uint32_t value, int digits)
    {
        static const char hex[] = "0123456789abcdef";

        for (int shift = 4 * (digits - 1); shift >= 0; shift -= 4)
        {
            *next++ = hex[(value >> shift) & 0xF];
        }

        return next;
    }

    char *AppendDecimal(char *next, uint32_t value)
    {
        char digits[10];
        int count = 0;

        do
        {
            digits[count++] = static_cast<char>('0' + (value % 10));
            value /= 10;
        } while (value != 0);

        while (count > 0)
        {
            *next++ = digits[--count];
        }

        return next;
    }

    const char *SpeedName(uint32_t speed)
    {
        switch (speed)
        {
        case DWC2_SPEED_HIGH:
            return "high-speed";
        case DWC2_SPEED_FULL:
            return "full-speed";
        default:
            return "low-speed";
        }
    }

    bool ValidControlPacket(uint32_t max_packet)
    {
        return (max_packet == 8) || (max_packet == 16) || (max_packet == 32) || (max_packet == 64);
    }
} // namespace

UsbClassCode UsbBus::EffectiveClass(const UsbBusDevice &device)
{
    if ((device.descriptor_.class_ == 0) && (device.configuration_.interface_count_ > 0))
    {
        const UsbInterface &first = device.configuration_.interfaces_[0];

        return {first.class_, first.subclass_, first.protocol_};
    }

    return {device.descriptor_.class_, device.descriptor_.subclass_, device.descriptor_.protocol_};
}

uint32_t UsbBus::DeviceCount() const
{
    uint32_t count = 0;

    for (const UsbBusDevice &device : devices_)
    {
        count += device.present_ ? 1 : 0;
    }

    return count;
}

int32_t UsbBus::SlotOf(uint32_t address) const
{
    for (uint32_t slot = 0; slot < USB_MAX_DEVICES; slot++)
    {
        if (devices_[slot].present_ && (devices_[slot].address_ == address))
        {
            return static_cast<int32_t>(slot);
        }
    }

    return -1;
}

void UsbBus::ForgetAll()
{
    for (UsbBusDevice &device : devices_)
    {
        device.present_ = false;
    }

    next_address_ = 1;
}

int32_t UsbBus::FreeSlot() const
{
    for (uint32_t slot = 0; slot < USB_MAX_DEVICES; slot++)
    {
        if (!devices_[slot].present_)
        {
            return static_cast<int32_t>(slot);
        }
    }

    return -1;
}

int32_t UsbBus::ChildOn(uint32_t hub, uint32_t port) const
{
    for (uint32_t slot = 0; slot < USB_MAX_DEVICES; slot++)
    {
        if (devices_[slot].present_ && (devices_[slot].parent_ == static_cast<int32_t>(hub)) && (devices_[slot].port_ == port))
        {
            return static_cast<int32_t>(slot);
        }
    }

    return -1;
}

Dwc2Endpoint UsbBus::ControlEndpoint(const UsbBusDevice &device) const
{
    return {.device_address_ = device.address_,
            .number_ = 0,
            .type_ = DWC2_ENDPOINT_CONTROL,
            .max_packet_ = device.descriptor_.max_packet_0_};
}

uint32_t UsbBus::ControlIn(const Dwc2Endpoint &endpoint, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                           uint16_t length)
{
    const Dwc2Completion completion = host_.Control(endpoint, {.request_type_ = request_type,
                                                               .request_ = request,
                                                               .value_ = value,
                                                               .index_ = index,
                                                               .length_ = length});

    if (completion.result_ != Dwc2Result::SUCCESS)
    {
        return 0;
    }

    const uint32_t received = (completion.actual_ < length) ? completion.actual_ : length;

    for (uint32_t i = 0; i < received; i++)
    {
        descriptor_bytes_[i] = host_.DataByte(DWC2_CONTROL_DATA_OFFSET + i);
    }

    return received;
}

bool UsbBus::ControlOut(const Dwc2Endpoint &endpoint, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index)
{
    const Dwc2Completion completion = host_.Control(endpoint, {.request_type_ = request_type,
                                                               .request_ = request,
                                                               .value_ = value,
                                                               .index_ = index,
                                                               .length_ = 0});

    return completion.result_ == Dwc2Result::SUCCESS;
}

void UsbBus::Enumerate(uint32_t speed, int32_t parent, uint32_t port)
{
    const bool behind_hub = parent >= 0;
    const UsbBusDevice *hub = behind_hub ? &devices_[parent] : nullptr;

    if (!UsbSpeedSupported(speed, behind_hub, behind_hub ? hub->speed_ : 0))
    {
        sc_Write((speed == DWC2_SPEED_LOW) ? "usb: low-speed devices are not supported\n"
                                           : "usb: full-speed device behind a high-speed hub needs split transactions; not supported\n");
        return;
    }

    if (behind_hub && (hub->tier_ + 1 > USB_HUB_MAX_TIERS))
    {
        sc_Write("usb: too many hubs between the device and the root port\n");
        return;
    }

    const int32_t slot = FreeSlot();

    if ((slot < 0) || (next_address_ > MAX_ADDRESS))
    {
        sc_Write("usb: no room for another device\n");
        return;
    }

    UsbBusDevice &device = devices_[slot];

    device = {};
    device.generation_ = next_generation_++;
    device.speed_ = speed;
    device.parent_ = parent;
    device.port_ = port;
    device.tier_ = behind_hub ? hub->tier_ + 1 : 0;

    if (!UsbPortPath(behind_hub ? hub->port_path_ : nullptr, port, device.port_path_, USB_PORT_PATH_LENGTH))
    {
        sc_Write("usb: the device's port path is too long\n");
        return;
    }

    //  At address 0 the control endpoint's packet size is unknown: a full-speed device may take 8 bytes at a time
    //      until its first 8 descriptor bytes say otherwise.

    Dwc2Endpoint endpoint{.device_address_ = 0,
                          .number_ = 0,
                          .type_ = DWC2_ENDPOINT_CONTROL,
                          .max_packet_ = (speed == DWC2_SPEED_HIGH) ? CONTROL_MAX_PACKET_HIGH_SPEED : CONTROL_MAX_PACKET_FULL_SPEED};

    if (ControlIn(endpoint, REQUEST_TYPE_IN, REQUEST_GET_DESCRIPTOR, DESCRIPTOR_DEVICE, 0, FIRST_DESCRIPTOR_LENGTH) < FIRST_DESCRIPTOR_LENGTH)
    {
        sc_Write("usb: the new device's descriptor could not be read\n");
        return;
    }

    endpoint.max_packet_ = descriptor_bytes_[7];

    if (!ValidControlPacket(endpoint.max_packet_))
    {
        sc_Write("usb: the new device reports an invalid control packet size\n");
        return;
    }

    const uint32_t address = next_address_;

    if (!ControlOut(endpoint, REQUEST_TYPE_OUT, REQUEST_SET_ADDRESS, static_cast<uint16_t>(address), 0))
    {
        sc_Write("usb: the new device did not take an address\n");
        return;
    }

    next_address_++;
    SleepMs(SET_ADDRESS_RECOVERY_MS);

    endpoint.device_address_ = address;
    device.address_ = address;

    device.descriptor_ =
        ParseDeviceDescriptor(descriptor_bytes_, ControlIn(endpoint, REQUEST_TYPE_IN, REQUEST_GET_DESCRIPTOR, DESCRIPTOR_DEVICE, 0,
                                                           USB_DEVICE_DESCRIPTOR_LENGTH));

    if (!device.descriptor_.valid_ || (device.descriptor_.max_packet_0_ != endpoint.max_packet_))
    {
        sc_Write("usb: the device descriptor is not valid\n");
        return;
    }

    const uint16_t total_length = ConfigurationTotalLength(
        descriptor_bytes_, ControlIn(endpoint, REQUEST_TYPE_IN, REQUEST_GET_DESCRIPTOR, DESCRIPTOR_CONFIGURATION, 0,
                                     USB_CONFIGURATION_DESCRIPTOR_LENGTH));

    if (total_length < USB_CONFIGURATION_DESCRIPTOR_LENGTH)
    {
        sc_Write("usb: the configuration descriptor is not valid\n");
        return;
    }

    const uint16_t wanted = (total_length < DWC2_CONTROL_DATA_SIZE) ? total_length : DWC2_CONTROL_DATA_SIZE;

    device.configuration_ = ParseConfiguration(
        descriptor_bytes_, ControlIn(endpoint, REQUEST_TYPE_IN, REQUEST_GET_DESCRIPTOR, DESCRIPTOR_CONFIGURATION, 0, wanted));

    if (!device.configuration_.valid_)
    {
        sc_Write("usb: the configuration descriptor is not valid\n");
        return;
    }

    if ((device.descriptor_.vendor_id_ == ETHERNET_VENDOR_ID) && (device.descriptor_.product_id_ == ETHERNET_PRODUCT_ID))
    {
        device.present_ = true;
        LogDevice(device);
        LogAboutDevice("usb: device ", device, " is the onboard Ethernet: left unclaimed\n");
        return;
    }

    if (!ControlOut(endpoint, REQUEST_TYPE_OUT, REQUEST_SET_CONFIGURATION, device.configuration_.value_, 0))
    {
        sc_Write("usb: the device could not be configured\n");
        return;
    }

    device.present_ = true;
    LogDevice(device);

    if (device.descriptor_.class_ == USB_CLASS_HUB)
    {
        InitializeHub(static_cast<uint32_t>(slot));
    }
}

void UsbBus::InitializeHub(uint32_t slot)
{
    UsbBusDevice &hub = devices_[slot];
    const Dwc2Endpoint endpoint = ControlEndpoint(hub);

    const UsbHubDescriptor descriptor = ParseHubDescriptor(
        descriptor_bytes_, ControlIn(endpoint, REQUEST_TYPE_CLASS_DEVICE_IN, REQUEST_GET_DESCRIPTOR, DESCRIPTOR_HUB, 0,
                                     HUB_DESCRIPTOR_REQUEST_LENGTH));

    if (!descriptor.valid_)
    {
        LogAboutDevice("usb: hub ", hub, "'s descriptor is not valid; its ports stay off\n");
        return;
    }

    for (uint32_t port = 1; port <= descriptor.ports_; port++)
    {
        if (!ControlOut(endpoint, REQUEST_TYPE_CLASS_OTHER_OUT, REQUEST_SET_FEATURE, USB_HUB_PORT_POWER, static_cast<uint16_t>(port)))
        {
            LogAboutDevice("usb: hub ", hub, " did not power a port\n");
        }
    }

    SleepMs(descriptor.power_on_to_good_ms_);

    hub.hub_ = true;
    hub.hub_ports_ = descriptor.ports_;
}

void UsbBus::PollHubs()
{
    const uint64_t now = Ticks();

    if ((last_hub_poll_ != 0) && (now - last_hub_poll_ < HUB_POLL_MS * TicksPerMillisecond()))
    {
        return;
    }

    last_hub_poll_ = now;

    for (uint32_t slot = 0; slot < USB_MAX_DEVICES; slot++)
    {
        if (devices_[slot].present_ && devices_[slot].hub_)
        {
            PollHub(slot);
        }
    }
}

void UsbBus::PollHub(uint32_t slot)
{
    const Dwc2Endpoint endpoint = ControlEndpoint(devices_[slot]);

    for (uint32_t port = 1; port <= devices_[slot].hub_ports_; port++)
    {
        //  A hub that disappeared while it was being polled ends the pass.

        if (!devices_[slot].present_)
        {
            return;
        }

        const UsbHubPortStatus status = DecodeHubPortStatus(
            descriptor_bytes_, ControlIn(endpoint, REQUEST_TYPE_CLASS_OTHER_IN, REQUEST_GET_STATUS, 0, static_cast<uint16_t>(port),
                                         USB_HUB_PORT_STATUS_LENGTH));

        if (!status.valid_)
        {
            continue;
        }

        const struct
        {
            bool changed_;
            uint16_t feature_;
        } changes[] = {{status.enable_changed_, USB_HUB_C_PORT_ENABLE},
                       {status.suspend_changed_, USB_HUB_C_PORT_SUSPEND},
                       {status.over_current_changed_, USB_HUB_C_PORT_OVER_CURRENT},
                       {status.reset_changed_, USB_HUB_C_PORT_RESET}};

        for (const auto &change : changes)
        {
            if (change.changed_)
            {
                ControlOut(endpoint, REQUEST_TYPE_CLASS_OTHER_OUT, REQUEST_CLEAR_FEATURE, change.feature_, static_cast<uint16_t>(port));
            }
        }

        if (!status.connection_changed_)
        {
            continue;
        }

        ControlOut(endpoint, REQUEST_TYPE_CLASS_OTHER_OUT, REQUEST_CLEAR_FEATURE, USB_HUB_C_PORT_CONNECTION, static_cast<uint16_t>(port));

        const int32_t child = ChildOn(slot, port);

        if (child >= 0)
        {
            Forget(static_cast<uint32_t>(child));
        }

        if (status.connected_)
        {
            ResetPortAndEnumerate(slot, port);
        }
    }
}

void UsbBus::ResetPortAndEnumerate(uint32_t hub, uint32_t port)
{
    const Dwc2Endpoint endpoint = ControlEndpoint(devices_[hub]);

    SleepMs(PORT_DEBOUNCE_MS);

    if (!ControlOut(endpoint, REQUEST_TYPE_CLASS_OTHER_OUT, REQUEST_SET_FEATURE, USB_HUB_PORT_RESET, static_cast<uint16_t>(port)))
    {
        LogAboutDevice("usb: hub ", devices_[hub], " did not reset a port\n");
        return;
    }

    UsbHubPortStatus status{};

    for (uint32_t waited = 0; waited <= PORT_RESET_TIMEOUT_MS; waited += PORT_RESET_POLL_MS)
    {
        status = DecodeHubPortStatus(descriptor_bytes_, ControlIn(endpoint, REQUEST_TYPE_CLASS_OTHER_IN, REQUEST_GET_STATUS, 0,
                                                                  static_cast<uint16_t>(port), USB_HUB_PORT_STATUS_LENGTH));

        if (status.valid_ && status.reset_changed_)
        {
            break;
        }

        SleepMs(PORT_RESET_POLL_MS);
    }

    if (!status.valid_ || !status.reset_changed_)
    {
        LogAboutDevice("usb: hub ", devices_[hub], "'s port reset did not finish\n");
        return;
    }

    ControlOut(endpoint, REQUEST_TYPE_CLASS_OTHER_OUT, REQUEST_CLEAR_FEATURE, USB_HUB_C_PORT_RESET, static_cast<uint16_t>(port));
    SleepMs(PORT_RECOVERY_MS);

    if (!status.connected_ || !status.enabled_)
    {
        LogAboutDevice("usb: hub ", devices_[hub], "'s port did not enable after its reset\n");
        return;
    }

    Enumerate(status.speed_, static_cast<int32_t>(hub), port);
}

void UsbBus::Forget(uint32_t slot)
{
    devices_[slot].present_ = false;

    LogAboutDevice("usb: device ", devices_[slot], " disconnected\n");

    for (uint32_t child = 0; child < USB_MAX_DEVICES; child++)
    {
        if (devices_[child].present_ && (devices_[child].parent_ == static_cast<int32_t>(slot)))
        {
            Forget(child);
        }
    }
}

void UsbBus::LogAboutDevice(const char *before, const UsbBusDevice &device, const char *after) const
{
    char line[128];
    char *next = AppendText(line, before);

    next = AppendDecimal(next, device.address_);
    next = AppendText(next, " (port ");
    next = AppendText(next, device.port_path_);
    next = AppendText(next, ")");
    next = AppendText(next, after);
    *next = 0;

    sc_Write(line);
}

void UsbBus::LogDevice(const UsbBusDevice &device) const
{
    const UsbClassCode code = EffectiveClass(device);

    char line[128];
    char *next = AppendText(line, "usb: device ");

    next = AppendDecimal(next, device.address_);
    next = AppendText(next, " port ");
    next = AppendText(next, device.port_path_);
    next = AppendText(next, " ");
    next = AppendText(next, SpeedName(device.speed_));
    next = AppendText(next, " ");
    next = AppendHex(next, device.descriptor_.vendor_id_, 4);
    next = AppendText(next, ":");
    next = AppendHex(next, device.descriptor_.product_id_, 4);
    next = AppendText(next, " class ");
    next = AppendHex(next, code.class_, 2);
    next = AppendText(next, "/");
    next = AppendHex(next, code.subclass_, 2);
    next = AppendText(next, "/");
    next = AppendHex(next, code.protocol_, 2);
    *next++ = '\n';
    *next = 0;

    sc_Write(line);
}
