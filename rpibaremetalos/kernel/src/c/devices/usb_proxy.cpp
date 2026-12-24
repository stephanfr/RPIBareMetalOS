// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/usb_proxy.h"

#include <string.h>

#include "asm_utility.h"
#include "platform/address_space_layout.h"
#include "services/driver_manager.h"
#include "synchronization.h"
#include "task/channels.h"
#include "task/mutex.h"
#include "task/task_impl.h"
#include "uapi/channels.h"

namespace
{
    using minstd::chrono::milliseconds;

    constexpr milliseconds CALL_TIMEOUT(2000);

    //  A mass-storage command may wait for the device to become ready, and may need reset recovery.

    constexpr milliseconds BLOCK_CALL_TIMEOUT(5000);

    //  Held from filling the data area's blocks, or calling to fill them, until they are used.

    task::Mutex blocks_lock;

    //  The channel's data area is the controller's DMA window: the driver maps it non-cacheable, so the kernel cleans
    //      and invalidates its own cacheable view around every call.

    void MaintainDataArea()
    {
        const uint64_t data_physical = ChannelDataPhysical(ChannelId::USB);

        if (data_physical != 0)
        {
            CleanAndInvalidateToPointOfCoherency(PhysicalToKernelVirtualAddress(data_physical), USB_DATA_SIZE);
        }
    }

    uint8_t *DataBlocks()
    {
        const uint64_t data_physical = ChannelDataPhysical(ChannelId::USB);

        return (data_physical == 0) ? nullptr
                                    : reinterpret_cast<uint8_t *>(PhysicalToKernelVirtualAddress(data_physical) + USB_DATA_BLOCKS_OFFSET);
    }

    //  The data area holds a write's blocks before the call, and a read's after it.

    UsbBlockCall BlockCall(uint32_t operation, uint32_t address, uint32_t lba, uint32_t blocks)
    {
        UsbBlockRequest request{.operation = operation, .device_address = address, .lba = lba, .blocks = blocks};
        UsbBlockCall outcome{CHANNEL_SUCCESS, {}};

        task::ChannelCall call;

        call.request = &request;
        call.request_length = sizeof(request);
        call.reply = &outcome.reply_;
        call.reply_capacity = sizeof(outcome.reply_);

        MaintainDataArea();

        const int result = GetChannel(ChannelId::USB).Call(call, BLOCK_CALL_TIMEOUT);

        MaintainDataArea();

        if (result == CHANNEL_TIMED_OUT)
        {
            RestartDriver(DriverId::USB);
        }

        if ((result != CHANNEL_SUCCESS) || (call.reply_length != sizeof(outcome.reply_)))
        {
            return {(result != CHANNEL_SUCCESS) ? result : CHANNEL_TOO_LONG, {}};
        }

        //  The driver's reply is untrusted: a count past the request is cut back.

        if (outcome.reply_.blocks > blocks)
        {
            outcome.reply_.blocks = blocks;
        }

        return outcome;
    }
} // namespace

int UsbList(UsbDeviceRecord *devices, uint32_t capacity)
{
    UsbRequest request{USB_OP_LIST};
    UsbListReply reply{};

    task::ChannelCall call;

    call.request = &request;
    call.request_length = sizeof(request);
    call.reply = &reply;
    call.reply_capacity = sizeof(reply);

    MaintainDataArea();

    const int result = GetChannel(ChannelId::USB).Call(call, CALL_TIMEOUT);

    MaintainDataArea();

    if (result == CHANNEL_TIMED_OUT)
    {
        RestartDriver(DriverId::USB);
    }

    if ((result != CHANNEL_SUCCESS) || (call.reply_length != sizeof(reply)))
    {
        return (result != CHANNEL_SUCCESS) ? result : CHANNEL_TOO_LONG;
    }

    if (reply.result != USB_SUCCESS)
    {
        return (reply.result < 0) ? reply.result : USB_BAD_REQUEST;
    }

    //  The driver's count is untrusted: bound it before using it.

    const uint32_t count = (reply.count < USB_MAX_DEVICES) ? reply.count : USB_MAX_DEVICES;
    const uint32_t copied = (count < capacity) ? count : capacity;

    if (copied > 0)
    {
        memcpy(devices, reply.devices, copied * sizeof(UsbDeviceRecord));
    }

    return static_cast<int>(count);
}

UsbBlockCall UsbCapacity(uint32_t address)
{
    return BlockCall(USB_OP_CAPACITY, address, 0, 0);
}

UsbBlockCall UsbReadBlocks(uint32_t address, uint32_t lba, uint32_t blocks, uint8_t *buffer, uint32_t capacity)
{
    uint8_t *data = DataBlocks();

    if (data == nullptr)
    {
        return {CHANNEL_NO_SERVER, {}};
    }

    LockGuard locked(blocks_lock);

    UsbBlockCall outcome = BlockCall(USB_OP_READ_BLOCKS, address, lba, blocks);

    if ((outcome.channel_result_ != CHANNEL_SUCCESS) || (outcome.reply_.result != USB_SUCCESS))
    {
        return outcome;
    }

    //  The block size is the driver's word: the bytes copied are bounded by the data area and the caller's buffer.

    const uint64_t moved = static_cast<uint64_t>(outcome.reply_.blocks) * outcome.reply_.block_size;
    const uint64_t bounded = (moved < USB_DATA_BLOCKS_SIZE) ? moved : USB_DATA_BLOCKS_SIZE;

    memcpy(buffer, data, (bounded < capacity) ? bounded : capacity);

    return outcome;
}

UsbBlockCall UsbWriteBlocks(uint32_t address, uint32_t lba, uint32_t blocks, const uint8_t *data, uint32_t length)
{
    uint8_t *blocks_area = DataBlocks();

    if (blocks_area == nullptr)
    {
        return {CHANNEL_NO_SERVER, {}};
    }

    if (length > USB_DATA_BLOCKS_SIZE)
    {
        return {CHANNEL_TOO_LONG, {}};
    }

    LockGuard locked(blocks_lock);

    memcpy(blocks_area, data, length);

    return BlockCall(USB_OP_WRITE_BLOCKS, address, lba, blocks);
}
