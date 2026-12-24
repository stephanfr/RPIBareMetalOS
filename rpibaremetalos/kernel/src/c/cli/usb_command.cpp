// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/usb_command.h"

#include <array>
#include <charconv>
#include <format>
#include <optional>
#include <string_view>
#include <string.h>

#include "devices/usb_chip.h"
#include "devices/usb_proxy.h"
#include "heaps.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "uapi/usb.h"

namespace cli::commands
{
    const CLIUsbCommand CLIUsbCommand::instance;

    namespace
    {
        //  A USB mass-storage interface: BOT, SCSI.

        constexpr uint8_t BOT_CLASS = 0x08;
        constexpr uint8_t BOT_SUBCLASS = 0x06;
        constexpr uint8_t BOT_PROTOCOL = 0x50;

        bool Matches(const char *token, const char *word)
        {
            return (token != nullptr) && (strncmp(token, word, 16) == 0);
        }

        const char *SpeedName(uint32_t speed)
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

        void List(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            if (!UsbPresent())
            {
                context << "usb: no USB controller here\n";
                return;
            }

            UsbDeviceRecord devices[USB_MAX_DEVICES];
            const int count = UsbList(devices, USB_MAX_DEVICES);

            if (count < 0)
            {
                context << minstd::format(buffer, "usb: the driver did not answer ({})\n", count);
                return;
            }

            if (count == 0)
            {
                context << "usb: no devices\n";
                return;
            }

            for (int i = 0; i < count; i++)
            {
                UsbDeviceRecord &device = devices[i];

                device.port_path[USB_PORT_PATH_LENGTH - 1] = '\0';

                context << minstd::format(buffer, "usb: device {} port {} {} {:04x}:{:04x} class {:02x}/{:02x}/{:02x}\n", device.address,
                                          device.port_path, SpeedName(device.speed), device.vendor_id, device.product_id,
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

        //  The address of the first mass-storage device listed, or 0 after saying why there is none.

        uint32_t FindStorage(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            if (!UsbPresent())
            {
                context << "usb: no USB controller here\n";
                return 0;
            }

            UsbDeviceRecord devices[USB_MAX_DEVICES];
            const int count = UsbList(devices, USB_MAX_DEVICES);

            if (count < 0)
            {
                context << minstd::format(buffer, "usb: the driver did not answer ({})\n", count);
                return 0;
            }

            for (int i = 0; (i < count) && (i < static_cast<int>(USB_MAX_DEVICES)); i++)
            {
                if ((devices[i].device_class == BOT_CLASS) && (devices[i].device_subclass == BOT_SUBCLASS) &&
                    (devices[i].device_protocol == BOT_PROTOCOL))
                {
                    return devices[i].address;
                }
            }

            context << "usb: no mass-storage device\n";
            return 0;
        }

        //  True when the call succeeded; otherwise says why it didn't.

        bool Succeeded(CLISessionContext &context, minstd::string_view operation, const UsbBlockCall &call)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            if (call.channel_result_ != CHANNEL_SUCCESS)
            {
                context << minstd::format(buffer, "usb: {} failed: the driver did not answer ({})\n", operation, call.channel_result_);
                return false;
            }

            if (call.reply_.result == USB_COMMAND_FAILED)
            {
                context << minstd::format(buffer, "usb: {} failed: sense {:02x}/{:02x}/{:02x}\n", operation, call.reply_.sense_key,
                                          call.reply_.sense_code, call.reply_.sense_qualifier);
                return false;
            }

            if (call.reply_.result != USB_SUCCESS)
            {
                context << minstd::format(buffer, "usb: {} failed ({})\n", operation, call.reply_.result);
                return false;
            }

            return true;
        }

        void Capacity(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const uint32_t address = FindStorage(context);

            if (address == 0)
            {
                return;
            }

            const UsbBlockCall call = UsbCapacity(address);

            if (!Succeeded(context, "capacity", call))
            {
                return;
            }

            const uint64_t bytes = static_cast<uint64_t>(call.reply_.block_count) * call.reply_.block_size;

            context << minstd::format(buffer, "usb: capacity {} blocks of {} bytes ({} MB)\n", call.reply_.block_count,
                                      call.reply_.block_size, bytes / (1024 * 1024));
        }

        //  The device's block size, once 'lba' and 'blocks' are known to fit it and the data area; 0 after saying
        //      why they don't.

        uint32_t CheckedBlockSize(CLISessionContext &context, uint32_t address, uint32_t lba, uint32_t blocks)
        {
            const UsbBlockCall call = UsbCapacity(address);

            if (!Succeeded(context, "capacity", call))
            {
                return 0;
            }

            const uint32_t block_size = call.reply_.block_size;

            if ((block_size == 0) || (blocks == 0) || (blocks > USB_DATA_BLOCKS_SIZE / block_size) ||
                (lba >= call.reply_.block_count) || (blocks > call.reply_.block_count - lba))
            {
                context << "usb: the blocks are past the device's end or more than one transfer holds\n";
                return 0;
            }

            return block_size;
        }

        void Read(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const minstd::optional<uint32_t> lba = ParseNumber(parser.NextToken(), 10);
            const minstd::optional<uint32_t> blocks = ParseNumber(parser.NextToken(), 10);

            if (!lba.has_value() || !blocks.has_value())
            {
                context << "Usage: usb read <lba> <count>\n";
                return;
            }

            const uint32_t address = FindStorage(context);
            const uint32_t block_size = (address != 0) ? CheckedBlockSize(context, address, *lba, *blocks) : 0;

            if (block_size == 0)
            {
                return;
            }

            auto data = dynamic_new<minstd::array<uint8_t, USB_DATA_BLOCKS_SIZE>>();
            const UsbBlockCall call = UsbReadBlocks(address, *lba, *blocks, data->data(), USB_DATA_BLOCKS_SIZE);

            if (!Succeeded(context, "read", call))
            {
                return;
            }

            const uint32_t length = call.reply_.blocks * block_size;
            const uint8_t first = (*data)[0];

            for (uint32_t offset = 0; offset < length; offset++)
            {
                if ((*data)[offset] != first)
                {
                    context << minstd::format(buffer, "usb: read {} block(s) at lba {}, bytes differ: {:02x} at 0, {:02x} at {}\n",
                                              call.reply_.blocks, *lba, first, (*data)[offset], offset);
                    return;
                }
            }

            context << minstd::format(buffer, "usb: read {} block(s) at lba {}, every byte {:02x}\n", call.reply_.blocks, *lba, first);
        }

        void Write(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const minstd::optional<uint32_t> lba = ParseNumber(parser.NextToken(), 10);
            const minstd::optional<uint32_t> blocks = ParseNumber(parser.NextToken(), 10);
            const minstd::optional<uint32_t> pattern = ParseNumber(parser.NextToken(), 16);

            if (!lba.has_value() || !blocks.has_value() || !pattern.has_value() || (*pattern > 0xFF))
            {
                context << "Usage: usb write <lba> <count> <pattern byte, hex>\n";
                return;
            }

            const uint32_t address = FindStorage(context);
            const uint32_t block_size = (address != 0) ? CheckedBlockSize(context, address, *lba, *blocks) : 0;

            if (block_size == 0)
            {
                return;
            }

            const uint32_t length = *blocks * block_size;
            auto data = dynamic_new<minstd::array<uint8_t, USB_DATA_BLOCKS_SIZE>>();

            memset(data->data(), static_cast<int>(*pattern), length);

            const UsbBlockCall call = UsbWriteBlocks(address, *lba, *blocks, data->data(), length);

            if (!Succeeded(context, "write", call))
            {
                return;
            }

            context << minstd::format(buffer, "usb: wrote {} block(s) at lba {}, every byte {:02x}\n", call.reply_.blocks, *lba, *pattern);
        }
    } // namespace

    void CLIUsbCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        const char *token = parser.NextToken();

        if (Matches(token, "list"))
        {
            List(context);
        }
        else if (Matches(token, "capacity"))
        {
            Capacity(context);
        }
        else if (Matches(token, "read"))
        {
            Read(parser, context);
        }
        else if (Matches(token, "write"))
        {
            Write(parser, context);
        }
        else
        {
            context << "Usage: usb list | capacity | read <lba> <count> | write <lba> <count> <pattern>\n";
        }
    }
} // namespace cli::commands
