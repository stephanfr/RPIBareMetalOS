// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "sd_card_device.h"

#include "sd_card.h"
#include "system_calls.h"

namespace
{
    constexpr uint32_t ATTEMPTS = 3;

    //  The driver's own waits give a sick card several seconds a command, so only far longer means that it has hung.

    constexpr uint64_t CALL_TIMEOUT_BASE_US = 10000000;
    constexpr uint64_t CALL_TIMEOUT_PER_BLOCK_US = 100000;

    static_assert(CALL_TIMEOUT_BASE_US >= CHANNEL_HUNG_US, "a driver that has hung can be restarted");
} // namespace

bool SdCardDevice::Connect()
{
    uint64_t data_size;

    return (sc_ChannelConnect(CHANNEL_NAME_SD_CARD, &channel_, &data_size) == CHANNEL_SUCCESS) && (data_size >= SD_CARD_DATA_SIZE);
}

uint32_t SdCardDevice::BlockSize() const
{
    return SD_CARD_BLOCK_SIZE;
}

BlockIOResultCodes SdCardDevice::Seek(uint64_t offset_in_blocks)
{
    offset_in_blocks_ = offset_in_blocks;

    return BlockIOResultCodes::SUCCESS;
}

ValueResult<BlockIOResultCodes, uint32_t> SdCardDevice::ReadFromBlock(uint8_t *buffer, uint32_t block_number, uint32_t blocks_to_read)
{
    using Result = ValueResult<BlockIOResultCodes, uint32_t>;

    const BlockIOResultCodes result = Transfer(false, buffer, block_number, blocks_to_read);

    return (result == BlockIOResultCodes::SUCCESS) ? Result::Success(blocks_to_read) : Result::Failure(result);
}

ValueResult<BlockIOResultCodes, uint32_t> SdCardDevice::ReadFromCurrentOffset(uint8_t *buffer, uint32_t blocks_to_read)
{
    return ReadFromBlock(buffer, static_cast<uint32_t>(offset_in_blocks_), blocks_to_read);
}

ValueResult<BlockIOResultCodes, uint32_t> SdCardDevice::WriteBlock(uint8_t *buffer, uint32_t block_number, uint32_t blocks_to_write)
{
    using Result = ValueResult<BlockIOResultCodes, uint32_t>;

    const BlockIOResultCodes result = Transfer(true, buffer, block_number, blocks_to_write);

    return (result == BlockIOResultCodes::SUCCESS) ? Result::Success(blocks_to_write) : Result::Failure(result);
}

//  A driver that exits during a call may have written the blocks: writing them again does no harm.

BlockIOResultCodes SdCardDevice::Transfer(bool write, uint8_t *buffer, uint32_t block, uint32_t count)
{
    while (count > 0)
    {
        const uint32_t blocks = (count < SD_CARD_MAX_BLOCKS) ? count : SD_CARD_MAX_BLOCKS;
        BlockIOResultCodes result = BlockIOResultCodes::SD_DRIVER_UNAVAILABLE;

        for (uint32_t attempt = 0; attempt < ATTEMPTS; attempt++)
        {
            const int call = TransferOnce(write, buffer, block, blocks, result);

            if (call == CHANNEL_TIMED_OUT)
            {
                sc_ServerRestart(channel_);
            }
            else if ((call != CHANNEL_SERVER_EXITED) && (call != CHANNEL_NO_SERVER))
            {
                break;
            }
        }

        if (result != BlockIOResultCodes::SUCCESS)
        {
            return result;
        }

        buffer += static_cast<size_t>(blocks) * SD_CARD_BLOCK_SIZE;
        block += blocks;
        count -= blocks;
    }

    return BlockIOResultCodes::SUCCESS;
}

int SdCardDevice::TransferOnce(bool write, uint8_t *buffer, uint32_t block, uint32_t count, BlockIOResultCodes &result)
{
    const SDCardRequest request = {.operation = static_cast<uint32_t>(write ? SD_CARD_WRITE : SD_CARD_READ), .block = block, .count = count};
    const uint64_t bytes = static_cast<uint64_t>(count) * SD_CARD_BLOCK_SIZE;
    SDCardReply reply = {};

    ChannelClientCall call = {};

    call.request = &request;
    call.request_length = sizeof(request);
    call.reply = &reply;
    call.reply_capacity = sizeof(reply);

    if (write)
    {
        call.data_out = buffer;
        call.data_out_length = bytes;
    }
    else
    {
        call.data_in = buffer;
        call.data_in_capacity = bytes;
    }

    call.timeout_microseconds = CALL_TIMEOUT_BASE_US + (CALL_TIMEOUT_PER_BLOCK_US * count);

    const int outcome = sc_ChannelCall(channel_, &call);

    if ((outcome != CHANNEL_SUCCESS) || (call.reply_length != sizeof(reply)))
    {
        result = BlockIOResultCodes::SD_DRIVER_FAILED;
    }
    else if (reply.result == SD_CARD_IO_FAILED)
    {
        result = BlockIOResultCodes::EMMC_DATA_COMMAND_MAX_RETRIES;
    }
    else if ((reply.result != SD_CARD_SUCCESS) || (reply.blocks != count) || (!write && (call.data_in_length != bytes)))
    {
        result = BlockIOResultCodes::SD_DRIVER_FAILED;
    }
    else
    {
        result = BlockIOResultCodes::SUCCESS;
    }

    return outcome;
}
