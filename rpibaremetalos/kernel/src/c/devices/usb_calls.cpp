// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/usb_calls.h"

#include <algorithm>

namespace
{
    using minstd::byte_region;
    using minstd::byte_view;

    //  A USB mass-storage interface: BOT, SCSI.

    constexpr uint8_t BOT_CLASS = 0x08;
    constexpr uint8_t BOT_SUBCLASS = 0x06;
    constexpr uint8_t BOT_PROTOCOL = 0x50;

    template <typename T>
    byte_view BytesOf(const T &message)
    {
        return byte_view(reinterpret_cast<const uint8_t *>(&message), sizeof(message));
    }

    template <typename T>
    byte_region RegionOf(T &message)
    {
        return byte_region(reinterpret_cast<uint8_t *>(&message), sizeof(message));
    }

    //  The driver's reply is not trusted: its counts are cut back to what was asked for, and blocks it read must come as data.

    UsbBlockCall AskForBlocks(const UsbBlockRequest &request, byte_view data = {}, byte_region received = {})
    {
        UsbBlockCall outcome;
        const UsbAnswer answer = AskUsb({.request_ = BytesOf(request), .reply_ = RegionOf(outcome.reply_), .data_ = data, .received_ = received});

        outcome.channel_result_ = answer.channel_result_;
        outcome.reply_.blocks = minstd::min(outcome.reply_.blocks, request.blocks);

        if ((request.operation == USB_OP_READ_BLOCKS) && outcome.Succeeded() &&
            (answer.received_ != static_cast<uint64_t>(outcome.reply_.blocks) * outcome.reply_.block_size))
        {
            outcome.reply_ = {.result = USB_BAD_REQUEST};
        }

        return outcome;
    }
} // namespace

UsbListCall UsbList()
{
    const UsbRequest request = {.operation = USB_OP_LIST};

    UsbListCall outcome;
    const UsbAnswer answer = AskUsb({.request_ = BytesOf(request), .reply_ = RegionOf(outcome.reply_)});

    outcome.channel_result_ = answer.channel_result_;
    outcome.reply_.count = minstd::min<uint32_t>(outcome.reply_.count, USB_MAX_DEVICES);

    return outcome;
}

minstd::optional<uint32_t> FindUsbStorage(const UsbListReply &devices)
{
    for (uint32_t i = 0; (i < devices.count) && (i < USB_MAX_DEVICES); i++)
    {
        const UsbDeviceRecord &device = devices.devices[i];

        if ((device.device_class == BOT_CLASS) && (device.device_subclass == BOT_SUBCLASS) && (device.device_protocol == BOT_PROTOCOL))
        {
            return device.address;
        }
    }

    return minstd::nullopt;
}

UsbBlockCall UsbCapacity(uint32_t address)
{
    return AskForBlocks({.operation = USB_OP_CAPACITY, .device_address = address, .lba = 0, .blocks = 0});
}

UsbBlockCall UsbReadBlocks(uint32_t address, uint32_t lba, uint32_t blocks, byte_region data)
{
    return AskForBlocks({.operation = USB_OP_READ_BLOCKS, .device_address = address, .lba = lba, .blocks = blocks}, {}, data);
}

UsbBlockCall UsbWriteBlocks(uint32_t address, uint32_t lba, uint32_t blocks, byte_view data)
{
    return AskForBlocks({.operation = USB_OP_WRITE_BLOCKS, .device_address = address, .lba = lba, .blocks = blocks}, data);
}
