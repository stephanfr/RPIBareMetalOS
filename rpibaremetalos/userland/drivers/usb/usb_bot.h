// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  USB mass storage, Bulk-Only Transport: the command block wrapper (CBW) sent on bulk OUT, the command status wrapper
//      (CSW) read back on bulk IN, and the SCSI commands and replies this driver uses.  Pure, so the host tests
//      compile it as it is.  Every field a device returns is checked before it is used.

#include <stdint.h>

#define BOT_CBW_LENGTH                  31
#define BOT_CSW_LENGTH                  13
#define BOT_CBW_SIGNATURE               0x43425355u
#define BOT_CSW_SIGNATURE               0x53425355u
#define BOT_MAX_CDB_LENGTH              16

#define BOT_INTERFACE_CLASS             0x08
#define BOT_INTERFACE_SUBCLASS_SCSI     0x06
#define BOT_INTERFACE_PROTOCOL          0x50

#define SCSI_INQUIRY_LENGTH             36
#define SCSI_SENSE_LENGTH               18
#define SCSI_READ_CAPACITY_LENGTH       8

struct BotCommand
{
    uint32_t tag_;
    uint32_t data_length_;
    bool data_in_;
    uint8_t lun_;
    uint8_t cdb_length_;
    uint8_t cdb_[BOT_MAX_CDB_LENGTH];
};

struct BotCbw
{
    uint8_t bytes_[BOT_CBW_LENGTH];
};

typedef enum class BotStatus : uint32_t
{
    PASSED = 0,
    FAILED,      //  the command failed: REQUEST SENSE says why
    PHASE_ERROR, //  the device lost track of the protocol: reset recovery
    INVALID,     //  not a CSW for this command: reset recovery
} BotStatus;

struct BotCsw
{
    BotStatus status_;
    uint32_t residue_; //  bytes of the data stage the device did not move
};

struct ScsiCapacity
{
    bool valid_;
    uint32_t blocks_; //  the last LBA plus one
    uint32_t block_size_;
};

struct ScsiSense
{
    bool valid_;
    uint8_t key_;
    uint8_t asc_;
    uint8_t ascq_;
};

BotCbw BuildBotCbw(const BotCommand &command);

//  The CSW in 'bytes' for the command with 'tag' and 'data_length': INVALID when it is short, its signature or tag is
//      wrong, its status is unknown, or its residue exceeds the data length.

BotCsw CheckBotCsw(const uint8_t *bytes, uint32_t length, uint32_t tag, uint32_t data_length);

BotCommand ScsiTestUnitReady(uint32_t tag, uint8_t lun);
BotCommand ScsiRequestSense(uint32_t tag, uint8_t lun);
BotCommand ScsiInquiry(uint32_t tag, uint8_t lun);
BotCommand ScsiReadCapacity10(uint32_t tag, uint8_t lun);
BotCommand ScsiRead10(uint32_t tag, uint8_t lun, uint32_t lba, uint16_t blocks, uint32_t block_size);
BotCommand ScsiWrite10(uint32_t tag, uint8_t lun, uint32_t lba, uint16_t blocks, uint32_t block_size);

//  READ CAPACITY(10)'s reply, big-endian.  Not valid_ when short, when the block size is 0 or over 4096, or when the
//      last LBA is 0xFFFFFFFF (a device too large for READ CAPACITY(10)).

ScsiCapacity ParseScsiCapacity(const uint8_t *bytes, uint32_t length);

//  Fixed-format sense data (response code 0x70 or 0x71).

ScsiSense ParseScsiSense(const uint8_t *bytes, uint32_t length);
