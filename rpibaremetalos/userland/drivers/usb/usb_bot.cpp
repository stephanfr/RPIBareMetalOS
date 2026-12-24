// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "usb_bot.h"

namespace
{
    constexpr uint8_t CBW_FLAGS_IN = 0x80;

    constexpr uint8_t SCSI_TEST_UNIT_READY = 0x00;
    constexpr uint8_t SCSI_REQUEST_SENSE = 0x03;
    constexpr uint8_t SCSI_INQUIRY = 0x12;
    constexpr uint8_t SCSI_READ_CAPACITY_10 = 0x25;
    constexpr uint8_t SCSI_READ_10 = 0x28;
    constexpr uint8_t SCSI_WRITE_10 = 0x2A;

    constexpr uint8_t CDB_6 = 6;
    constexpr uint8_t CDB_10 = 10;

    constexpr uint32_t MAX_BLOCK_SIZE = 4096;
    constexpr uint8_t SENSE_CURRENT = 0x70;
    constexpr uint8_t SENSE_DEFERRED = 0x71;
    constexpr uint8_t SENSE_RESPONSE_CODE_MASK = 0x7F;

    void PutLittle32(uint8_t *bytes, uint32_t value)
    {
        bytes[0] = static_cast<uint8_t>(value);
        bytes[1] = static_cast<uint8_t>(value >> 8);
        bytes[2] = static_cast<uint8_t>(value >> 16);
        bytes[3] = static_cast<uint8_t>(value >> 24);
    }

    void PutBig32(uint8_t *bytes, uint32_t value)
    {
        bytes[0] = static_cast<uint8_t>(value >> 24);
        bytes[1] = static_cast<uint8_t>(value >> 16);
        bytes[2] = static_cast<uint8_t>(value >> 8);
        bytes[3] = static_cast<uint8_t>(value);
    }

    uint32_t Little32(const uint8_t *bytes)
    {
        return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
    }

    uint32_t Big32(const uint8_t *bytes)
    {
        return (static_cast<uint32_t>(bytes[0]) << 24) | (bytes[1] << 16) | (bytes[2] << 8) | bytes[3];
    }

    BotCommand Command(uint32_t tag, uint8_t lun, uint32_t data_length, bool data_in, uint8_t cdb_length, uint8_t operation)
    {
        BotCommand command{};

        command.tag_ = tag;
        command.lun_ = lun;
        command.data_length_ = data_length;
        command.data_in_ = data_in;
        command.cdb_length_ = cdb_length;
        command.cdb_[0] = operation;

        return command;
    }

    BotCommand Transfer10(uint32_t tag, uint8_t lun, uint8_t operation, bool data_in, uint32_t lba, uint16_t blocks, uint32_t block_size)
    {
        BotCommand command = Command(tag, lun, static_cast<uint32_t>(blocks) * block_size, data_in, CDB_10, operation);

        PutBig32(&command.cdb_[2], lba);
        command.cdb_[7] = static_cast<uint8_t>(blocks >> 8);
        command.cdb_[8] = static_cast<uint8_t>(blocks);

        return command;
    }
} // namespace

BotCbw BuildBotCbw(const BotCommand &command)
{
    BotCbw cbw{};
    const uint8_t cdb_length = (command.cdb_length_ > BOT_MAX_CDB_LENGTH) ? BOT_MAX_CDB_LENGTH : command.cdb_length_;

    PutLittle32(&cbw.bytes_[0], BOT_CBW_SIGNATURE);
    PutLittle32(&cbw.bytes_[4], command.tag_);
    PutLittle32(&cbw.bytes_[8], command.data_length_);
    cbw.bytes_[12] = command.data_in_ ? CBW_FLAGS_IN : 0;
    cbw.bytes_[13] = command.lun_ & 0x0F;
    cbw.bytes_[14] = cdb_length;

    for (uint32_t i = 0; i < cdb_length; i++)
    {
        cbw.bytes_[15 + i] = command.cdb_[i];
    }

    return cbw;
}

BotCsw CheckBotCsw(const uint8_t *bytes, uint32_t length, uint32_t tag, uint32_t data_length)
{
    if ((length < BOT_CSW_LENGTH) || (Little32(&bytes[0]) != BOT_CSW_SIGNATURE) || (Little32(&bytes[4]) != tag))
    {
        return {BotStatus::INVALID, 0};
    }

    const uint32_t residue = Little32(&bytes[8]);

    if ((bytes[12] > static_cast<uint8_t>(BotStatus::PHASE_ERROR)) || (residue > data_length))
    {
        return {BotStatus::INVALID, 0};
    }

    return {static_cast<BotStatus>(bytes[12]), residue};
}

BotCommand ScsiTestUnitReady(uint32_t tag, uint8_t lun)
{
    return Command(tag, lun, 0, false, CDB_6, SCSI_TEST_UNIT_READY);
}

BotCommand ScsiRequestSense(uint32_t tag, uint8_t lun)
{
    BotCommand command = Command(tag, lun, SCSI_SENSE_LENGTH, true, CDB_6, SCSI_REQUEST_SENSE);

    command.cdb_[4] = SCSI_SENSE_LENGTH;

    return command;
}

BotCommand ScsiInquiry(uint32_t tag, uint8_t lun)
{
    BotCommand command = Command(tag, lun, SCSI_INQUIRY_LENGTH, true, CDB_6, SCSI_INQUIRY);

    command.cdb_[4] = SCSI_INQUIRY_LENGTH;

    return command;
}

BotCommand ScsiReadCapacity10(uint32_t tag, uint8_t lun)
{
    return Command(tag, lun, SCSI_READ_CAPACITY_LENGTH, true, CDB_10, SCSI_READ_CAPACITY_10);
}

BotCommand ScsiRead10(uint32_t tag, uint8_t lun, uint32_t lba, uint16_t blocks, uint32_t block_size)
{
    return Transfer10(tag, lun, SCSI_READ_10, true, lba, blocks, block_size);
}

BotCommand ScsiWrite10(uint32_t tag, uint8_t lun, uint32_t lba, uint16_t blocks, uint32_t block_size)
{
    return Transfer10(tag, lun, SCSI_WRITE_10, false, lba, blocks, block_size);
}

ScsiCapacity ParseScsiCapacity(const uint8_t *bytes, uint32_t length)
{
    if (length < SCSI_READ_CAPACITY_LENGTH)
    {
        return {};
    }

    const uint32_t last_lba = Big32(&bytes[0]);
    const uint32_t block_size = Big32(&bytes[4]);

    if ((last_lba == 0xFFFFFFFFu) || (block_size == 0) || (block_size > MAX_BLOCK_SIZE))
    {
        return {};
    }

    return {true, last_lba + 1, block_size};
}

ScsiSense ParseScsiSense(const uint8_t *bytes, uint32_t length)
{
    if (length < 14)
    {
        return {};
    }

    const uint8_t response_code = bytes[0] & SENSE_RESPONSE_CODE_MASK;

    if ((response_code != SENSE_CURRENT) && (response_code != SENSE_DEFERRED))
    {
        return {};
    }

    return {true, static_cast<uint8_t>(bytes[2] & 0x0F), bytes[12], bytes[13]};
}
