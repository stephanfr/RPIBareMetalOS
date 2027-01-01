// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "usb_mass_storage.h"

#include "system_calls.h"

namespace
{
    //  In the DMA memory, past what the host uses for control transfers.  An IN stage rounds up to a whole packet.

    constexpr uint32_t BLOCKS_OFFSET = 0x1000;
    constexpr uint32_t CBW_OFFSET = 0x5000;
    constexpr uint32_t CSW_OFFSET = CBW_OFFSET + USB_MAX_PACKET;
    constexpr uint32_t REPLY_OFFSET = CSW_OFFSET + USB_MAX_PACKET;
    constexpr uint32_t REPLY_LENGTH = USB_MAX_PACKET;

    static_assert(DWC2_CONTROL_DATA_OFFSET + DWC2_CONTROL_DATA_SIZE <= BLOCKS_OFFSET, "the blocks start past the control transfers");
    static_assert(BLOCKS_OFFSET + USB_DATA_SIZE <= CBW_OFFSET, "the blocks end where the CBW starts");
    static_assert(REPLY_OFFSET + REPLY_LENGTH <= USB_DMA_SIZE - 2 * USB_MAX_TRANSFER, "EL2 refuses a buffer past here");
    static_assert(USB_DATA_SIZE <= USB_MAX_TRANSFER * 4, "a data stage is at most four channel transfers at high speed");

    constexpr uint32_t BULK_CHANNEL = 1;
    constexpr uint32_t BULK_TIMEOUT_MS = 1000;
    constexpr uint32_t READY_ATTEMPTS = 10;
    constexpr uint32_t READY_RETRY_MS = 100;

    constexpr uint8_t REQUEST_TYPE_ENDPOINT_OUT = 0x02;
    constexpr uint8_t REQUEST_TYPE_CLASS_INTERFACE_IN = 0xA1;
    constexpr uint8_t REQUEST_TYPE_CLASS_INTERFACE_OUT = 0x21;
    constexpr uint8_t REQUEST_CLEAR_FEATURE = 1;
    constexpr uint16_t FEATURE_ENDPOINT_HALT = 0;
    constexpr uint8_t BOT_RESET = 0xFF;
    constexpr uint8_t BOT_GET_MAX_LUN = 0xFE;

    constexpr uint8_t SCSI_PERIPHERAL_TYPE_MASK = 0x1F;
    constexpr uint8_t SCSI_DIRECT_ACCESS = 0x00;

    constexpr uint32_t ENDPOINT_NUMBER_MASK = 0x0F;
    constexpr uint16_t MAX_BLOCKS_PER_COMMAND = 0xFFFF;

    bool ValidBulkPacket(uint16_t max_packet)
    {
        return (max_packet > 0) && (max_packet <= USB_MAX_PACKET) && ((max_packet % 4) == 0);
    }

    uint32_t Smaller(uint32_t a, uint32_t b)
    {
        return (a < b) ? a : b;
    }
} // namespace

UsbStorageReply UsbMassStorage::Capacity(uint32_t address)
{
    const OpenResult open = Open(address);

    return (open.unit_ == nullptr) ? open.failure_ : Reply(*open.unit_, UsbStorageResult::SUCCESS);
}

UsbStorageReply UsbMassStorage::ReadBlocks(uint32_t address, uint32_t lba, uint32_t blocks, uint8_t *data)
{
    const OpenResult open = Open(address);

    if (open.unit_ == nullptr)
    {
        return open.failure_;
    }

    if (!ValidBlocks(*open.unit_, lba, blocks))
    {
        return Reply(*open.unit_, UsbStorageResult::BAD_REQUEST);
    }

    const UsbStorageReply moved = MoveBlocks(*open.unit_, lba, blocks, false);

    if (moved.result_ == UsbStorageResult::SUCCESS)
    {
        host_.CopyFromDma(BLOCKS_OFFSET, data, blocks * open.unit_->block_size_);
    }

    return moved;
}

UsbStorageReply UsbMassStorage::WriteBlocks(uint32_t address, uint32_t lba, uint32_t blocks, const uint8_t *data, uint32_t length)
{
    const OpenResult open = Open(address);

    if (open.unit_ == nullptr)
    {
        return open.failure_;
    }

    if (!ValidBlocks(*open.unit_, lba, blocks) || (length != blocks * open.unit_->block_size_))
    {
        return Reply(*open.unit_, UsbStorageResult::BAD_REQUEST);
    }

    host_.CopyToDma(BLOCKS_OFFSET, data, length);

    return MoveBlocks(*open.unit_, lba, blocks, true);
}

UsbStorageReply UsbMassStorage::Sense(uint32_t address)
{
    const OpenResult open = Open(address);

    if (open.unit_ == nullptr)
    {
        return open.failure_;
    }

    RequestSense(*open.unit_);

    return Reply(*open.unit_, UsbStorageResult::SUCCESS);
}

UsbStorageReply UsbMassStorage::Reply(const Unit &unit, UsbStorageResult result, uint32_t blocks) const
{
    return {.result_ = result,
            .block_size_ = unit.block_size_,
            .block_count_ = unit.block_count_,
            .blocks_ = blocks,
            .sense_ = unit.sense_};
}

UsbStorageReply UsbMassStorage::Failure(Unit &unit, CommandResult result)
{
    if (result == CommandResult::FAILED)
    {
        RequestSense(unit);
        return Reply(unit, UsbStorageResult::COMMAND_FAILED);
    }

    return Reply(unit, UsbStorageResult::IO_FAILED);
}

bool UsbMassStorage::FindInterface(const UsbBusDevice &device, Unit &unit) const
{
    const UsbConfiguration &configuration = device.configuration_;

    for (uint32_t i = 0; (i < configuration.interface_count_) && (i < USB_MAX_INTERFACES); i++)
    {
        const UsbInterface &interface = configuration.interfaces_[i];

        if ((interface.class_ != BOT_INTERFACE_CLASS) || (interface.subclass_ != BOT_INTERFACE_SUBCLASS_SCSI) ||
            (interface.protocol_ != BOT_INTERFACE_PROTOCOL) || (interface.bulk_in_.address_ == 0) ||
            (interface.bulk_out_.address_ == 0) || !ValidBulkPacket(interface.bulk_in_.max_packet_) ||
            !ValidBulkPacket(interface.bulk_out_.max_packet_))
        {
            continue;
        }

        unit.control_ = {.device_address_ = device.address_,
                         .number_ = 0,
                         .type_ = DWC2_ENDPOINT_CONTROL,
                         .max_packet_ = device.descriptor_.max_packet_0_};
        unit.in_ = {.device_address_ = device.address_,
                    .number_ = interface.bulk_in_.address_ & ENDPOINT_NUMBER_MASK,
                    .type_ = DWC2_ENDPOINT_BULK,
                    .max_packet_ = interface.bulk_in_.max_packet_};
        unit.out_ = {.device_address_ = device.address_,
                     .number_ = interface.bulk_out_.address_ & ENDPOINT_NUMBER_MASK,
                     .type_ = DWC2_ENDPOINT_BULK,
                     .max_packet_ = interface.bulk_out_.max_packet_};
        unit.interface_ = interface.number_;

        return true;
    }

    return false;
}

UsbMassStorage::OpenResult UsbMassStorage::Open(uint32_t address)
{
    const int32_t slot = bus_.SlotOf(address);
    const UsbStorageReply no_device{.result_ = UsbStorageResult::NO_DEVICE, .block_size_ = 0, .block_count_ = 0, .blocks_ = 0, .sense_ = {}};

    if (slot < 0)
    {
        return {nullptr, no_device};
    }

    const UsbBusDevice &device = bus_.Device(static_cast<uint32_t>(slot));
    Unit &unit = units_[slot];

    if (unit.open_ && (unit.generation_ == device.generation_))
    {
        return {&unit, {}};
    }

    unit = {};

    if (!FindInterface(device, unit))
    {
        return {nullptr, no_device};
    }

    //  A configured device's bulk endpoints start at DATA0.

    unit.generation_ = device.generation_;
    unit.in_pid_ = DWC2_PID_DATA0;
    unit.out_pid_ = DWC2_PID_DATA0;

    //  Only LUN 0 is used; a device with one LUN may STALL GET_MAX_LUN, and the next SETUP clears that.

    const Dwc2Completion lun = host_.Control(unit.control_, {.request_type_ = REQUEST_TYPE_CLASS_INTERFACE_IN,
                                                             .request_ = BOT_GET_MAX_LUN,
                                                             .value_ = 0,
                                                             .index_ = unit.interface_,
                                                             .length_ = 1});

    if ((lun.result_ != Dwc2Result::SUCCESS) && (lun.result_ != Dwc2Result::STALL))
    {
        return {nullptr, Reply(unit, UsbStorageResult::IO_FAILED)};
    }

    unit.lun_ = 0;

    CommandOutcome outcome = Run(unit, ScsiInquiry(tag_++, unit.lun_), REPLY_OFFSET);

    if (outcome.result_ != CommandResult::PASSED)
    {
        return {nullptr, Failure(unit, outcome.result_)};
    }

    if ((outcome.moved_ == 0) || ((host_.DataByte(REPLY_OFFSET) & SCSI_PERIPHERAL_TYPE_MASK) != SCSI_DIRECT_ACCESS))
    {
        sc_Write("usb: the mass-storage device is not a direct-access block device\n");
        return {nullptr, no_device};
    }

    //  A device just attached reports a unit attention, or isn't ready yet, until its sense has been read.

    for (uint32_t attempt = 0;; attempt++)
    {
        outcome = Run(unit, ScsiTestUnitReady(tag_++, unit.lun_), 0);

        if (outcome.result_ == CommandResult::PASSED)
        {
            break;
        }

        if ((outcome.result_ == CommandResult::IO_FAILED) || (attempt + 1 >= READY_ATTEMPTS))
        {
            return {nullptr, Failure(unit, outcome.result_)};
        }

        RequestSense(unit);
        sc_Sleep(static_cast<uint64_t>(READY_RETRY_MS) * 1000);
    }

    outcome = Run(unit, ScsiReadCapacity10(tag_++, unit.lun_), REPLY_OFFSET);

    if (outcome.result_ != CommandResult::PASSED)
    {
        return {nullptr, Failure(unit, outcome.result_)};
    }

    uint8_t capacity_bytes[SCSI_READ_CAPACITY_LENGTH];
    const uint32_t received = Smaller(outcome.moved_, SCSI_READ_CAPACITY_LENGTH);

    CopyOut(REPLY_OFFSET, capacity_bytes, received);

    const ScsiCapacity capacity = ParseScsiCapacity(capacity_bytes, received);

    if (!capacity.valid_)
    {
        sc_Write("usb: the mass-storage device reported a capacity this driver can't use\n");
        return {nullptr, Reply(unit, UsbStorageResult::IO_FAILED)};
    }

    unit.block_size_ = capacity.block_size_;
    unit.block_count_ = capacity.blocks_;
    unit.open_ = true;

    return {&unit, {}};
}

bool UsbMassStorage::ValidBlocks(const Unit &unit, uint32_t lba, uint32_t blocks) const
{
    return (blocks != 0) && (blocks <= MAX_BLOCKS_PER_COMMAND) && (blocks <= USB_DATA_SIZE / unit.block_size_) &&
           (lba < unit.block_count_) && (blocks <= unit.block_count_ - lba);
}

//  Between the device and the DMA memory.

UsbStorageReply UsbMassStorage::MoveBlocks(Unit &unit, uint32_t lba, uint32_t blocks, bool write)
{
    const uint32_t length = blocks * unit.block_size_;
    const BotCommand command = write ? ScsiWrite10(tag_++, unit.lun_, lba, static_cast<uint16_t>(blocks), unit.block_size_)
                                     : ScsiRead10(tag_++, unit.lun_, lba, static_cast<uint16_t>(blocks), unit.block_size_);

    const CommandOutcome outcome = Run(unit, command, BLOCKS_OFFSET);

    if (outcome.result_ != CommandResult::PASSED)
    {
        return Failure(unit, outcome.result_);
    }

    if (outcome.moved_ != length)
    {
        return Reply(unit, UsbStorageResult::IO_FAILED, outcome.moved_ / unit.block_size_);
    }

    return Reply(unit, UsbStorageResult::SUCCESS, blocks);
}

UsbMassStorage::CommandOutcome UsbMassStorage::Run(Unit &unit, const BotCommand &command, uint32_t data_offset)
{
    const BotCbw cbw = BuildBotCbw(command);

    for (uint32_t i = 0; i < BOT_CBW_LENGTH; i++)
    {
        host_.SetDataByte(CBW_OFFSET + i, cbw.bytes_[i]);
    }

    const Dwc2Completion sent = host_.Transfer(
        BULK_CHANNEL, unit.out_, {.in_ = false, .pid_ = unit.out_pid_, .offset_ = CBW_OFFSET, .length_ = BOT_CBW_LENGTH},
        BULK_TIMEOUT_MS);

    if (sent.result_ != Dwc2Result::SUCCESS)
    {
        ResetRecovery(unit);
        return {CommandResult::IO_FAILED, 0};
    }

    unit.out_pid_ = sent.next_pid_;

    const int32_t moved = (command.data_length_ > 0) ? DataStage(unit, command, data_offset) : 0;

    if (moved < 0)
    {
        ResetRecovery(unit);
        return {CommandResult::IO_FAILED, 0};
    }

    const BotCsw csw = ReadCsw(unit, command.tag_, command.data_length_);

    switch (csw.status_)
    {
    case BotStatus::PASSED:
        return {CommandResult::PASSED, static_cast<uint32_t>(moved)};

    case BotStatus::FAILED:
        return {CommandResult::FAILED, static_cast<uint32_t>(moved)};

    default:
        ResetRecovery(unit);
        return {CommandResult::IO_FAILED, 0};
    }
}

int32_t UsbMassStorage::DataStage(Unit &unit, const BotCommand &command, uint32_t data_offset)
{
    const bool in = command.data_in_;
    const Dwc2Endpoint &endpoint = in ? unit.in_ : unit.out_;
    uint32_t &pid = in ? unit.in_pid_ : unit.out_pid_;

    //  A channel transfer takes at most USB_MAX_TRANSFER / USB_MAX_PACKET packets, so 2 KB at full speed.

    const uint32_t most = Smaller(USB_MAX_TRANSFER, (USB_MAX_TRANSFER / USB_MAX_PACKET) * endpoint.max_packet_);
    uint32_t moved = 0;

    while (moved < command.data_length_)
    {
        const uint32_t length = Smaller(command.data_length_ - moved, most);

        const Dwc2Completion completion = host_.Transfer(
            BULK_CHANNEL, endpoint, {.in_ = in, .pid_ = pid, .offset_ = data_offset + moved, .length_ = length}, BULK_TIMEOUT_MS);

        if (completion.result_ == Dwc2Result::STALL)
        {
            //  The device ends a data stage it won't finish with a STALL; the CSW still follows.

            return ClearHalt(unit, in) ? static_cast<int32_t>(moved) : -1;
        }

        if (completion.result_ != Dwc2Result::SUCCESS)
        {
            return -1;
        }

        pid = completion.next_pid_;
        moved += completion.actual_;

        if (in && (completion.actual_ < length))
        {
            break;
        }
    }

    return static_cast<int32_t>(moved);
}

BotCsw UsbMassStorage::ReadCsw(Unit &unit, uint32_t tag, uint32_t data_length)
{
    //  A STALL on the CSW is cleared and the CSW read once more.

    for (uint32_t attempt = 0; attempt < 2; attempt++)
    {
        const Dwc2Completion completion = host_.Transfer(
            BULK_CHANNEL, unit.in_, {.in_ = true, .pid_ = unit.in_pid_, .offset_ = CSW_OFFSET, .length_ = BOT_CSW_LENGTH},
            BULK_TIMEOUT_MS);

        if (completion.result_ == Dwc2Result::STALL)
        {
            if (!ClearHalt(unit, true))
            {
                break;
            }

            continue;
        }

        if (completion.result_ != Dwc2Result::SUCCESS)
        {
            break;
        }

        unit.in_pid_ = completion.next_pid_;

        uint8_t bytes[BOT_CSW_LENGTH];

        CopyOut(CSW_OFFSET, bytes, BOT_CSW_LENGTH);

        return CheckBotCsw(bytes, (completion.actual_ == BOT_CSW_LENGTH) ? BOT_CSW_LENGTH : 0, tag, data_length);
    }

    return {BotStatus::INVALID, 0};
}

void UsbMassStorage::RequestSense(Unit &unit)
{
    const CommandOutcome outcome = Run(unit, ScsiRequestSense(tag_++, unit.lun_), REPLY_OFFSET);

    unit.sense_ = {};

    if (outcome.result_ == CommandResult::PASSED)
    {
        uint8_t bytes[SCSI_SENSE_LENGTH];
        const uint32_t received = Smaller(outcome.moved_, SCSI_SENSE_LENGTH);

        CopyOut(REPLY_OFFSET, bytes, received);
        unit.sense_ = ParseScsiSense(bytes, received);
    }
}

void UsbMassStorage::ResetRecovery(Unit &unit)
{
    host_.Control(unit.control_, {.request_type_ = REQUEST_TYPE_CLASS_INTERFACE_OUT,
                                  .request_ = BOT_RESET,
                                  .value_ = 0,
                                  .index_ = unit.interface_,
                                  .length_ = 0});

    ClearHalt(unit, true);
    ClearHalt(unit, false);
}

bool UsbMassStorage::ClearHalt(Unit &unit, bool in)
{
    const Dwc2Endpoint &endpoint = in ? unit.in_ : unit.out_;

    const Dwc2Completion completion = host_.Control(
        unit.control_, {.request_type_ = REQUEST_TYPE_ENDPOINT_OUT,
                        .request_ = REQUEST_CLEAR_FEATURE,
                        .value_ = FEATURE_ENDPOINT_HALT,
                        .index_ = static_cast<uint16_t>(endpoint.number_ | (in ? USB_ENDPOINT_IN : 0)),
                        .length_ = 0});

    //  Clearing a halt resets the endpoint's toggle, on the device and here.

    (in ? unit.in_pid_ : unit.out_pid_) = DWC2_PID_DATA0;

    return completion.result_ == Dwc2Result::SUCCESS;
}

void UsbMassStorage::CopyOut(uint32_t offset, uint8_t *bytes, uint32_t length) const
{
    for (uint32_t i = 0; i < length; i++)
    {
        bytes[i] = host_.DataByte(offset + i);
    }
}
