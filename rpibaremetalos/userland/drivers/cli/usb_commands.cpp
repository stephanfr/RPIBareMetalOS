// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <array>
#include <charconv>
#include <format>
#include <optional>

#include "commands.h"
#include "devices/usb_calls.h"
#include "inspect.h"

namespace
{
    using cli::CommandParser;
    using minstd::string_view;

    using block_data = minstd::array<uint8_t, USB_DATA_SIZE>;

    //  The least after which the kernel restarts a driver that didn't answer, and longer than any request takes it.

    constexpr uint64_t CALL_TIMEOUT_US = CHANNEL_HUNG_US;

    //  Empty if the kernel refused, which it does only to a program without the right.

    minstd::optional<uint32_t> Channel()
    {
        static minstd::optional<uint32_t> channel;

        uint32_t handle;
        uint64_t data_size;

        if (!channel && (sc_ChannelConnect(CHANNEL_NAME_USB, &handle, &data_size) == CHANNEL_SUCCESS))
        {
            channel = handle;
        }

        return channel;
    }

    string_view SpeedName(uint32_t speed)
    {
        switch (speed)
        {
        case USB_SPEED_HIGH:
            return "high-speed";
        case USB_SPEED_FULL:
            return "full-speed";
        case USB_SPEED_LOW:
            return "low-speed";
        default:
            return "unknown";
        }
    }

    //  The devices, or nothing after saying why there is no list.

    minstd::optional<UsbListReply> Devices(Session &session)
    {
        line_buffer line;
        const auto system = InspectSystem();

        if (system && (system->has_usb_ == 0))
        {
            session << "usb: no USB controller here\n";
            return minstd::nullopt;
        }

        const UsbListCall call = UsbList();

        if (!call.Succeeded())
        {
            session << minstd::format(line, "usb: the driver did not answer ({})\n",
                                      (call.channel_result_ != CHANNEL_SUCCESS) ? call.channel_result_ : call.reply_.result);
            return minstd::nullopt;
        }

        return call.reply_;
    }

    void List(Session &session)
    {
        line_buffer line;
        const auto devices = Devices(session);

        if (!devices)
        {
            return;
        }

        if (devices->count == 0)
        {
            session << "usb: no devices\n";
        }

        for (uint32_t i = 0; i < devices->count; i++)
        {
            const UsbDeviceRecord &device = devices->devices[i];

            session << minstd::format(line, "usb: device {} port {} {} {:04x}:{:04x} class {:02x}/{:02x}/{:02x}\n", device.address,
                                      TextOf(device.port_path), SpeedName(device.speed), device.vendor_id, device.product_id,
                                      device.device_class, device.device_subclass, device.device_protocol);
        }
    }

    minstd::optional<uint32_t> ParseNumber(const char *token, int base)
    {
        if (token == nullptr)
        {
            return minstd::nullopt;
        }

        const char *end = token + strnlen(token, 16);
        uint32_t value = 0;
        const minstd::from_chars_result parsed = minstd::from_chars(token, end, value, base);

        if (!parsed || (parsed.ptr != end))
        {
            return minstd::nullopt;
        }

        return value;
    }

    //  The first mass-storage device listed, or nothing after saying why there is none.

    minstd::optional<uint32_t> FindStorage(Session &session)
    {
        const auto devices = Devices(session);

        if (!devices)
        {
            return minstd::nullopt;
        }

        const minstd::optional<uint32_t> address = FindUsbStorage(*devices);

        if (!address)
        {
            session << "usb: no mass-storage device\n";
        }

        return address;
    }

    //  True when the call succeeded; otherwise says why it didn't.

    bool Succeeded(Session &session, string_view operation, const UsbBlockCall &call)
    {
        line_buffer line;

        if (call.channel_result_ != CHANNEL_SUCCESS)
        {
            session << minstd::format(line, "usb: {} failed: the driver did not answer ({})\n", operation, call.channel_result_);
        }
        else if (call.reply_.result == USB_COMMAND_FAILED)
        {
            session << minstd::format(line, "usb: {} failed: sense {:02x}/{:02x}/{:02x}\n", operation, call.reply_.sense_key,
                                      call.reply_.sense_code, call.reply_.sense_qualifier);
        }
        else if (call.reply_.result != USB_SUCCESS)
        {
            session << minstd::format(line, "usb: {} failed ({})\n", operation, call.reply_.result);
        }

        return call.Succeeded();
    }

    void Capacity(Session &session)
    {
        line_buffer line;
        const minstd::optional<uint32_t> address = FindStorage(session);

        if (!address)
        {
            return;
        }

        const UsbBlockCall call = UsbCapacity(*address);

        if (!Succeeded(session, "capacity", call))
        {
            return;
        }

        const uint64_t bytes = static_cast<uint64_t>(call.reply_.block_count) * call.reply_.block_size;

        session << minstd::format(line, "usb: capacity {} blocks of {} bytes ({} MB)\n", call.reply_.block_count,
                                  call.reply_.block_size, bytes / (1024 * 1024));
    }

    struct Extent
    {
        uint32_t address_;
        uint32_t lba_;
        uint32_t blocks_;
        uint32_t length_;       //  in bytes
    };

    //  The blocks on the first mass-storage device, once they are known to fit it and one call; nothing after saying why not.

    minstd::optional<Extent> FindExtent(Session &session, uint32_t lba, uint32_t blocks)
    {
        const minstd::optional<uint32_t> address = FindStorage(session);

        if (!address)
        {
            return minstd::nullopt;
        }

        const UsbBlockCall call = UsbCapacity(*address);

        if (!Succeeded(session, "capacity", call))
        {
            return minstd::nullopt;
        }

        const uint32_t block_size = call.reply_.block_size;

        if ((block_size == 0) || (blocks == 0) || (blocks > USB_DATA_SIZE / block_size) ||
            (lba >= call.reply_.block_count) || (blocks > call.reply_.block_count - lba))
        {
            session << "usb: the blocks are past the device's end or more than one transfer holds\n";
            return minstd::nullopt;
        }

        return Extent{.address_ = *address, .lba_ = lba, .blocks_ = blocks, .length_ = blocks * block_size};
    }

    void Read(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const minstd::optional<uint32_t> lba = ParseNumber(parser.NextToken(), 10);
        const minstd::optional<uint32_t> blocks = ParseNumber(parser.NextToken(), 10);

        if (!lba || !blocks)
        {
            session << "Usage: usb read <lba> <count>\n";
            return;
        }

        const minstd::optional<Extent> extent = FindExtent(session, *lba, *blocks);

        if (!extent)
        {
            return;
        }

        auto data = dynamic_new<block_data>();

        if (!data)
        {
            session << "usb: no memory\n";
            return;
        }

        const UsbBlockCall call = UsbReadBlocks(extent->address_, extent->lba_, extent->blocks_, minstd::byte_region(*data));

        if (!Succeeded(session, "read", call))
        {
            return;
        }

        const minstd::byte_view read = minstd::byte_view(*data).first(static_cast<size_t>(call.reply_.blocks) * call.reply_.block_size);
        const uint8_t first = read[0];

        for (size_t offset = 0; offset < read.length(); offset++)
        {
            if (read[offset] != first)
            {
                session << minstd::format(line, "usb: read {} block(s) at lba {}, bytes differ: {:02x} at 0, {:02x} at {}\n",
                                          call.reply_.blocks, extent->lba_, first, read[offset], offset);
                return;
            }
        }

        session << minstd::format(line, "usb: read {} block(s) at lba {}, every byte {:02x}\n", call.reply_.blocks, extent->lba_, first);
    }

    void Write(CommandParser &parser, Session &session)
    {
        line_buffer line;
        const minstd::optional<uint32_t> lba = ParseNumber(parser.NextToken(), 10);
        const minstd::optional<uint32_t> blocks = ParseNumber(parser.NextToken(), 10);
        const minstd::optional<uint32_t> pattern = ParseNumber(parser.NextToken(), 16);

        if (!lba || !blocks || !pattern || (*pattern > 0xFF))
        {
            session << "Usage: usb write <lba> <count> <pattern byte, hex>\n";
            return;
        }

        const minstd::optional<Extent> extent = FindExtent(session, *lba, *blocks);

        if (!extent)
        {
            return;
        }

        auto data = dynamic_new<block_data>();

        if (!data)
        {
            session << "usb: no memory\n";
            return;
        }

        data->fill(static_cast<uint8_t>(*pattern));

        const UsbBlockCall call =
            UsbWriteBlocks(extent->address_, extent->lba_, extent->blocks_, minstd::byte_view(*data).first(extent->length_));

        if (Succeeded(session, "write", call))
        {
            session << minstd::format(line, "usb: wrote {} block(s) at lba {}, every byte {:02x}\n", call.reply_.blocks, extent->lba_, *pattern);
        }
    }
} // namespace

//  The program's own part of devices/usb_calls.h.

UsbAnswer AskUsb(const UsbCall &call)
{
    const minstd::optional<uint32_t> channel = Channel();

    if (!channel)
    {
        return {.channel_result_ = CHANNEL_NOT_PERMITTED, .received_ = 0};
    }

    //  The call takes addresses, which a byte_region gives only through its view.

    ChannelClientCall request = {.request = call.request_.data(),
                                 .request_length = call.request_.length(),
                                 .reply = const_cast<uint8_t *>(call.reply_.view().data()),
                                 .reply_capacity = call.reply_.length(),
                                 .data_out = call.data_.data(),
                                 .data_out_length = call.data_.length(),
                                 .data_in = const_cast<uint8_t *>(call.received_.view().data()),
                                 .data_in_capacity = call.received_.length(),
                                 .timeout_microseconds = CALL_TIMEOUT_US};

    const int result = sc_ChannelCall(*channel, &request);

    if (result == CHANNEL_TIMED_OUT)
    {
        sc_ServerRestart(*channel);
    }

    if ((result == CHANNEL_SUCCESS) && (request.reply_length != call.reply_.length()))
    {
        return {.channel_result_ = CHANNEL_TOO_LONG, .received_ = 0};
    }

    return {.channel_result_ = result, .received_ = request.data_in_length};
}

void Usb(CommandParser &parser, Session &session)
{
    const char *token = parser.NextToken();
    const string_view action = (token != nullptr) ? string_view(token) : string_view();

    if (action == "list")
    {
        List(session);
    }
    else if (action == "capacity")
    {
        Capacity(session);
    }
    else if (action == "read")
    {
        Read(parser, session);
    }
    else if (action == "write")
    {
        Write(parser, session);
    }
    else
    {
        session << "Usage: usb list | capacity | read <lba> <count> | write <lba> <count> <pattern>\n";
    }
}
