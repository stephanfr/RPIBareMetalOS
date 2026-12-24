// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "usb_descriptors.h"

namespace
{
    uint16_t Little16(const uint8_t *bytes)
    {
        return static_cast<uint16_t>(bytes[0] | (bytes[1] << 8));
    }

    constexpr uint16_t ENDPOINT_MAX_PACKET_MASK = 0x7FF;
    constexpr uint8_t ENDPOINT_TRANSFER_MASK = 0x3;
} // namespace

UsbDeviceDescriptor ParseDeviceDescriptor(const uint8_t *bytes, uint32_t length)
{
    UsbDeviceDescriptor descriptor{};

    if ((length < USB_DEVICE_DESCRIPTOR_LENGTH) || (bytes[0] < USB_DEVICE_DESCRIPTOR_LENGTH) || (bytes[1] != USB_DESCRIPTOR_DEVICE))
    {
        return descriptor;
    }

    descriptor.usb_version_ = Little16(&bytes[2]);
    descriptor.class_ = bytes[4];
    descriptor.subclass_ = bytes[5];
    descriptor.protocol_ = bytes[6];
    descriptor.max_packet_0_ = bytes[7];
    descriptor.vendor_id_ = Little16(&bytes[8]);
    descriptor.product_id_ = Little16(&bytes[10]);
    descriptor.configurations_ = bytes[17];
    descriptor.valid_ = true;

    return descriptor;
}

uint16_t ConfigurationTotalLength(const uint8_t *bytes, uint32_t length)
{
    if ((length < USB_CONFIGURATION_DESCRIPTOR_LENGTH) || (bytes[0] < USB_CONFIGURATION_DESCRIPTOR_LENGTH) ||
        (bytes[1] != USB_DESCRIPTOR_CONFIGURATION))
    {
        return 0;
    }

    return Little16(&bytes[2]);
}

UsbConfiguration ParseConfiguration(const uint8_t *bytes, uint32_t length)
{
    UsbConfiguration configuration{};
    const uint16_t total_length = ConfigurationTotalLength(bytes, length);

    if (total_length < USB_CONFIGURATION_DESCRIPTOR_LENGTH)
    {
        return configuration;
    }

    const uint32_t limit = (total_length < length) ? total_length : length;

    configuration.value_ = bytes[5];
    configuration.total_length_ = total_length;
    configuration.valid_ = true;

    UsbInterface *current = nullptr;

    for (uint32_t offset = bytes[0]; offset + 2 <= limit;)
    {
        const uint32_t descriptor_length = bytes[offset];
        const uint8_t type = bytes[offset + 1];

        if ((descriptor_length < 2) || (offset + descriptor_length > limit))
        {
            break;
        }

        const uint8_t *descriptor = &bytes[offset];

        if (type == USB_DESCRIPTOR_INTERFACE)
        {
            if (descriptor_length < USB_INTERFACE_DESCRIPTOR_LENGTH)
            {
                break;
            }

            current = nullptr;

            if ((descriptor[3] == 0) && (configuration.interface_count_ < USB_MAX_INTERFACES))
            {
                current = &configuration.interfaces_[configuration.interface_count_++];
                current->number_ = descriptor[2];
                current->class_ = descriptor[5];
                current->subclass_ = descriptor[6];
                current->protocol_ = descriptor[7];
            }
        }
        else if (type == USB_DESCRIPTOR_ENDPOINT)
        {
            if (descriptor_length < USB_ENDPOINT_DESCRIPTOR_LENGTH)
            {
                break;
            }

            if ((current != nullptr) && ((descriptor[3] & ENDPOINT_TRANSFER_MASK) == USB_ENDPOINT_TRANSFER_BULK))
            {
                UsbEndpoint &endpoint = ((descriptor[2] & USB_ENDPOINT_IN) != 0) ? current->bulk_in_ : current->bulk_out_;

                if (endpoint.address_ == 0)
                {
                    endpoint.address_ = descriptor[2];
                    endpoint.max_packet_ = Little16(&descriptor[4]) & ENDPOINT_MAX_PACKET_MASK;
                }
            }
        }

        offset += descriptor_length;
    }

    return configuration;
}
