// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "devices/block_io.h"

//  The SD card, by calls to its driver.  A call that fails as the driver restarts or is replaced is made again: the same blocks
//      read or written twice are the same.

class SdCardDevice final : public BlockIODevice
{
public:
    SdCardDevice()
        : BlockIODevice(true, "SD CARD", "SD CARD")
    {
    }

    //  Before any other call.

    bool Connect();

    uint32_t BlockSize() const override;

    BlockIOResultCodes Seek(uint64_t offset_in_blocks) override;

    ValueResult<BlockIOResultCodes, uint32_t> ReadFromBlock(uint8_t *buffer, uint32_t block_number, uint32_t blocks_to_read) override;
    ValueResult<BlockIOResultCodes, uint32_t> ReadFromCurrentOffset(uint8_t *buffer, uint32_t blocks_to_read) override;
    ValueResult<BlockIOResultCodes, uint32_t> WriteBlock(uint8_t *buffer, uint32_t block_number, uint32_t blocks_to_write) override;

private:
    uint32_t channel_ = 0;
    uint64_t offset_in_blocks_ = 0;

    BlockIOResultCodes Transfer(bool write, uint8_t *buffer, uint32_t block, uint32_t count);
    int TransferOnce(bool write, uint8_t *buffer, uint32_t block, uint32_t count, BlockIOResultCodes &result);
};
