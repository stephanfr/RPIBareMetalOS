// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  USB mass storage over Bulk-Only Transport: a device's BOT interface found and opened on first use, then SCSI
//      commands through it.  Blocks, the CBW, the CSW and short replies pass through the controller's DMA memory, and the
//      blocks are copied between it and the caller's.  A device that loses track of the protocol gets BOT reset
//      recovery, and its endpoints start again at DATA0.

#include <stdint.h>

#include "dwc2_host.h"
#include "usb.h"
#include "usb_bot.h"
#include "usb_bus.h"

typedef enum class UsbStorageResult : uint32_t
{
    SUCCESS = 0,
    BAD_REQUEST,
    NO_DEVICE,      //  nothing at that address, or not a BOT SCSI device
    IO_FAILED,
    COMMAND_FAILED, //  the device failed the command: sense_ says why
} UsbStorageResult;

struct UsbStorageReply
{
    UsbStorageResult result_;
    uint32_t block_size_;
    uint32_t block_count_;
    uint32_t blocks_; //  blocks moved
    ScsiSense sense_;
};

class UsbMassStorage
{
private:
    struct Unit
    {
        bool open_;
        uint32_t generation_;
        Dwc2Endpoint control_;
        Dwc2Endpoint in_;
        Dwc2Endpoint out_;
        uint32_t in_pid_;
        uint32_t out_pid_;
        uint16_t interface_;
        uint8_t lun_;
        uint32_t block_size_;
        uint32_t block_count_;
        ScsiSense sense_; //  the last sense read
    };

    typedef enum class CommandResult : uint32_t
    {
        PASSED = 0,
        FAILED,    //  CSW status 1
        IO_FAILED, //  the transport failed: the unit has had reset recovery
    } CommandResult;

    struct CommandOutcome
    {
        CommandResult result_;
        uint32_t moved_; //  bytes of the data stage moved
    };

    //  The opened unit, or the reply to fail the request with when unit_ is null.

    struct OpenResult
    {
        Unit *unit_;
        UsbStorageReply failure_;
    };

public:
    UsbMassStorage(Dwc2Host &host, const UsbBus &bus)
        : host_(host),
          bus_(bus)
    {
    }

    //  Opens the device on first use: GET_MAX_LUN, INQUIRY, TEST UNIT READY until it is ready, READ CAPACITY(10).

    UsbStorageReply Capacity(uint32_t address);

    //  'blocks' blocks from 'lba' into 'data', which takes USB_DATA_SIZE bytes.

    UsbStorageReply ReadBlocks(uint32_t address, uint32_t lba, uint32_t blocks, uint8_t *data);

    //  To the device.  BAD_REQUEST unless 'length' is that of the blocks.

    UsbStorageReply WriteBlocks(uint32_t address, uint32_t lba, uint32_t blocks, const uint8_t *data, uint32_t length);

    //  REQUEST SENSE: what the device says about its last command.

    UsbStorageReply Sense(uint32_t address);

private:
    Dwc2Host &host_;
    const UsbBus &bus_;
    Unit units_[USB_MAX_DEVICES] = {};
    uint32_t tag_ = 1;

    OpenResult Open(uint32_t address);
    bool FindInterface(const UsbBusDevice &device, Unit &unit) const;
    bool ValidBlocks(const Unit &unit, uint32_t lba, uint32_t blocks) const;
    UsbStorageReply MoveBlocks(Unit &unit, uint32_t lba, uint32_t blocks, bool write);
    UsbStorageReply Reply(const Unit &unit, UsbStorageResult result, uint32_t blocks = 0) const;

    //  A command's failure as the request's reply: its sense when the device failed it.

    UsbStorageReply Failure(Unit &unit, CommandResult result);

    CommandOutcome Run(Unit &unit, const BotCommand &command, uint32_t data_offset);

    //  The bytes moved, or -1 when the transport failed.  A STALL ends the stage early, its halt cleared.

    int32_t DataStage(Unit &unit, const BotCommand &command, uint32_t data_offset);

    //  The CSW, or INVALID when it could not be read.

    BotCsw ReadCsw(Unit &unit, uint32_t tag, uint32_t data_length);

    void RequestSense(Unit &unit);
    void ResetRecovery(Unit &unit);
    bool ClearHalt(Unit &unit, bool in);
    void CopyOut(uint32_t offset, uint8_t *bytes, uint32_t length) const;
};
