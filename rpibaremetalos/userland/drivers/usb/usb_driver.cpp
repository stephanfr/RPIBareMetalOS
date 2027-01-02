// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The USB host driver: the Pi 3's DWC2 controller, serving the usb channel (usb.h).  The kernel power-cycled the
//      controller and declared its DMA memory to EL2 before starting this driver.

#include "dwc2_host.h"
#include "start_information.h"
#include "system_calls.h"
#include "usb.h"
#include "usb_bus.h"
#include "usb_mass_storage.h"
#include "usb_rights.h"

static_assert((DWC2_SPEED_HIGH == USB_SPEED_HIGH) && (DWC2_SPEED_FULL == USB_SPEED_FULL) && (DWC2_SPEED_LOW == USB_SPEED_LOW),
              "the records carry the controller's speed as it is");

namespace
{
    constexpr uint32_t PORT_POLL_MS = 100;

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

    void LogCore(const Dwc2Identity &identity)
    {
        char line[96];
        char *next = AppendText(line, "usb: DWC2 core ");

        next = AppendHex(next, identity.core_id, 8);
        next = AppendText(next, ", ");
        next = AppendDecimal(next, identity.channels);
        next = AppendText(next, " host channels\n");
        *next = 0;

        sc_Write(line);
    }

    int32_t ResultCode(UsbStorageResult result)
    {
        switch (result)
        {
        case UsbStorageResult::SUCCESS:
            return USB_SUCCESS;
        case UsbStorageResult::NO_DEVICE:
            return USB_NO_DEVICE;
        case UsbStorageResult::IO_FAILED:
            return USB_IO_FAILED;
        case UsbStorageResult::COMMAND_FAILED:
            return USB_COMMAND_FAILED;
        default:
            return USB_BAD_REQUEST;
        }
    }

    void ServeBlocks(uint32_t channel, uint64_t page, int length, uint64_t data_length, uint32_t operation, UsbMassStorage &storage)
    {
        const volatile UsbBlockRequest *request = reinterpret_cast<const volatile UsbBlockRequest *>(page + CHANNEL_REQUEST_OFFSET);
        volatile UsbBlockReply *reply = reinterpret_cast<volatile UsbBlockReply *>(page + CHANNEL_REPLY_OFFSET);

        uint8_t *data = reinterpret_cast<uint8_t *>(page + CHANNEL_DATA_OFFSET);
        uint64_t data_returned = 0;

        UsbStorageReply answer{.result_ = UsbStorageResult::BAD_REQUEST, .block_size_ = 0, .block_count_ = 0, .blocks_ = 0, .sense_ = {}};

        if (length >= static_cast<int>(sizeof(UsbBlockRequest)))
        {
            //  Read once: the page could change under a second read.

            const uint32_t address = request->device_address;
            const uint32_t lba = request->lba;
            const uint32_t blocks = request->blocks;

            switch (operation)
            {
            case USB_OP_CAPACITY:
                answer = storage.Capacity(address);
                break;
            case USB_OP_READ_BLOCKS:
                answer = storage.ReadBlocks(address, lba, blocks, data);
                data_returned = (answer.result_ == UsbStorageResult::SUCCESS) ? static_cast<uint64_t>(answer.blocks_) * answer.block_size_ : 0;
                break;
            case USB_OP_WRITE_BLOCKS:
                answer = storage.WriteBlocks(address, lba, blocks, data, static_cast<uint32_t>(data_length));
                break;
            default:
                answer = storage.Sense(address);
                break;
            }
        }

        reply->result = ResultCode(answer.result_);
        reply->block_size = answer.block_size_;
        reply->block_count = answer.block_count_;
        reply->blocks = answer.blocks_;
        reply->sense_key = answer.sense_.key_;
        reply->sense_code = answer.sense_.asc_;
        reply->sense_qualifier = answer.sense_.ascq_;
        reply->reserved = 0;

        sc_ChannelReply(channel, sizeof(UsbBlockReply), data_returned);
    }

    void Refuse(uint32_t channel, uint64_t page, uint32_t operation)
    {
        if (operation == USB_OP_LIST)
        {
            volatile UsbListReply *reply = reinterpret_cast<volatile UsbListReply *>(page + CHANNEL_REPLY_OFFSET);

            reply->result = USB_NOT_PERMITTED;
            reply->count = 0;
            sc_ChannelReply(channel, sizeof(UsbListReply), 0);
            return;
        }

        const UsbBlockReply refused = {.result = USB_NOT_PERMITTED, .block_size = 0, .block_count = 0, .blocks = 0,
                                       .sense_key = 0, .sense_code = 0, .sense_qualifier = 0, .reserved = 0};

        __builtin_memcpy(reinterpret_cast<void *>(page + CHANNEL_REPLY_OFFSET), &refused, sizeof(refused));
        sc_ChannelReply(channel, sizeof(refused), 0);
    }

    void Serve(uint32_t channel, uint64_t page, int length, uint64_t data_length, const ClientScopes &client, const UsbBus &bus, UsbMassStorage &storage)
    {
        const volatile UsbRequest *request = reinterpret_cast<const volatile UsbRequest *>(page + CHANNEL_REQUEST_OFFSET);
        volatile UsbListReply *reply = reinterpret_cast<volatile UsbListReply *>(page + CHANNEL_REPLY_OFFSET);

        const uint32_t operation = (length >= static_cast<int>(sizeof(UsbRequest))) ? request->operation : 0;

        if ((operation >= USB_OP_LIST) && (operation <= USB_OP_SENSE) && !MayAskUsbFor(client, operation))
        {
            Refuse(channel, page, operation);
            return;
        }

        if ((operation >= USB_OP_CAPACITY) && (operation <= USB_OP_SENSE))
        {
            ServeBlocks(channel, page, length, data_length, operation, storage);
            return;
        }

        if (operation != USB_OP_LIST)
        {
            reply->result = USB_BAD_REQUEST;
            reply->count = 0;
            sc_ChannelReply(channel, sizeof(UsbListReply), 0);
            return;
        }

        uint32_t count = 0;

        for (uint32_t slot = 0; slot < USB_MAX_DEVICES; slot++)
        {
            const UsbBusDevice &device = bus.Device(slot);

            if (!device.present_)
            {
                continue;
            }

            const UsbClassCode code = UsbBus::EffectiveClass(device);
            volatile UsbDeviceRecord &record = reply->devices[count++];

            record.address = device.address_;

            for (uint32_t c = 0; c < USB_PORT_PATH_LENGTH; c++)
            {
                record.port_path[c] = device.port_path_[c];
            }

            record.speed = device.speed_;
            record.vendor_id = device.descriptor_.vendor_id_;
            record.product_id = device.descriptor_.product_id_;
            record.device_class = code.class_;
            record.device_subclass = code.subclass_;
            record.device_protocol = code.protocol_;
            record.reserved = 0;
        }

        reply->result = USB_SUCCESS;
        reply->count = count;
        sc_ChannelReply(channel, sizeof(UsbListReply), 0);
    }
} // namespace

extern "C" int main(const StartInformation *start)
{
    const uint64_t arg = start->argument_;

    uint32_t device;
    uint32_t channel;
    uint64_t registers;
    uint64_t page;
    uint64_t data_size;

    if (USB_ARGUMENT_BUS(arg) == 0)
    {
        sc_Write("usb: no DMA memory\n");
        return 1;
    }

    if (sc_ProgramTakeOver() != PROGRAM_SUCCESS)
    {
        sc_Write("usb: it could not take over\n");
        return 1;
    }

    if (sc_DeviceOpen(DEVICE_NAME_USB, &device, &registers) != DEVICE_SUCCESS)
    {
        sc_Write("usb: the USB controller did not open\n");
        return 1;
    }

    static Dwc2Host host(device, registers, USB_ARGUMENT_BUS(arg));
    static UsbBus bus(host);
    static UsbMassStorage storage(host, bus);

    Dwc2Identity identity{};

    if (!host.Identify(identity))
    {
        sc_Write("usb: not a DWC2 core with internal DMA\n");
        return 1;
    }

    LogCore(identity);

    if (!host.Initialize())
    {
        sc_Write("usb: the controller did not initialize\n");
        return 1;
    }

    if ((sc_ChannelOpen(CHANNEL_NAME_USB, &channel, &page, &data_size) != CHANNEL_SUCCESS) || (data_size < USB_DATA_SIZE))
    {
        sc_Write("usb: the usb channel did not open\n");
        return 1;
    }

    //  The controller's interrupt ends the channel's receive with CHANNEL_EVENT, so one wait covers requests,
    //      interrupts and the port poll.

    if (sc_InterruptRoute(device, channel) != DEVICE_SUCCESS)
    {
        sc_Write("usb: the USB interrupt could not be routed\n");
        return 1;
    }

    static ScopesOfClients<UsbRights, 4> clients;

    for (;;)
    {
        ChannelRequest from = {};

        const int length = sc_ChannelReceiveFrom(channel, static_cast<uint64_t>(PORT_POLL_MS) * 1000, &from);

        //  The kernel power-cycles the controller before the next driver has it.

        if (length == CHANNEL_QUIESCE)
        {
            sc_ProgramHandOver();
            continue;
        }

        if (length >= 0)
        {
            Serve(channel, page, length, from.data_length, clients.Of(channel, from.client), bus, storage);
        }
        else if (length == CHANNEL_CLIENT_EXITED)
        {
            clients.Forget(from.client);
        }
        else if ((length != CHANNEL_EVENT) && (length != CHANNEL_TIMED_OUT))
        {
            sc_Write("usb: a receive failed\n");
            return 1;
        }

        //  Every pass, whatever woke it: events merge, and the registers, not the wake, say what happened.

        switch (host.PollRootPort())
        {
        case RootPortEvent::CONNECTED:
            bus.EnumerateRootPort(host.RootPortSpeed());
            break;

        case RootPortEvent::DISCONNECTED:
            bus.ForgetAll();
            break;

        case RootPortEvent::NONE:
            break;
        }

        bus.PollHubs();

        host.ServiceInterrupt();
    }
}
