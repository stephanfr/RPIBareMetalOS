// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "sdio.h"

//  From the SD Association's SDIO Simplified Specification.

namespace
{
    constexpr uint32_t CMD_IO_SEND_OP_COND = CMD_INDEX(5) | CMD_RESPONSE_48;
    constexpr uint32_t CMD_IO_RW_DIRECT = CMD_INDEX(52) | CMD_RESPONSE_48 | CMD_CRC;
    constexpr uint32_t CMD_IO_RW_EXTENDED = CMD_INDEX(53) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA;

    constexpr uint32_t OCR_READY = 1u << 31;
    constexpr uint32_t OCR_3V2_3V4 = 0x00300000;

    constexpr uint32_t OcrFunctions(uint32_t ocr)
    {
        return (ocr >> 28) & 0x7;
    }

    constexpr uint32_t ARGUMENT_WRITE = 1u << 31;
    constexpr uint32_t ARGUMENT_BLOCK_MODE = 1u << 27;
    constexpr uint32_t ARGUMENT_INCREMENT = 1u << 26;

    constexpr uint32_t ArgumentFunction(uint32_t function)
    {
        return (function & 0x7) << 28;
    }

    constexpr uint32_t ArgumentAddress(uint32_t address)
    {
        return (address & 0x1FFFF) << 9;
    }

    //  The R5 response's flags: CRC error, illegal command, error, function number, out of range.

    constexpr uint32_t R5Flags(uint32_t response)
    {
        return (response >> 8) & 0xFF;
    }

    constexpr uint32_t R5_ERRORS = 0xCB;

    constexpr uint8_t BUS_WIDTH_MASK = 0x03;
    constexpr uint8_t BUS_WIDTH_FOUR = 0x02;
    constexpr uint8_t CARD_DETECT_DISABLE = 0x80; //  the pull-up on DAT3, which four-bit mode doesn't want

    constexpr uint8_t BUS_SPEED_SUPPORTS_HIGH = 0x01;
    constexpr uint8_t BUS_SPEED_ENABLE_HIGH = 0x02;

    constexpr uint32_t FUNCTION1_BLOCK_SIZE = 64;
    constexpr uint32_t FUNCTION2_BLOCK_SIZE = 512;

    constexpr uint32_t READY_ATTEMPTS = 100;
    constexpr uint32_t READY_POLL_MS = 10;

    constexpr uint8_t ABORT_RESET = 0x08; //  CCCR RES: reset the I/O functions
} // namespace

int Sdio::CheckResponse()
{
    return ((R5Flags(host_->Response(0)) & R5_ERRORS) != 0) ? SDHCI_FAILED : SDHCI_OK;
}

int Sdio::Direct(uint32_t argument, uint8_t *value)
{
    const int result = host_->IssueCommand(CMD_IO_RW_DIRECT, argument, 1000);

    if ((result != SDHCI_OK) || (CheckResponse() != SDHCI_OK))
    {
        return (result != SDHCI_OK) ? result : SDHCI_FAILED;
    }

    if (value != nullptr)
    {
        *value = static_cast<uint8_t>(host_->Response(0));
    }

    return SDHCI_OK;
}

int Sdio::Read8(uint32_t function, uint32_t address, uint8_t *value)
{
    return Direct(ArgumentFunction(function) | ArgumentAddress(address), value);
}

int Sdio::Write8(uint32_t function, uint32_t address, uint8_t value)
{
    return Direct(ARGUMENT_WRITE | ArgumentFunction(function) | ArgumentAddress(address) | value, nullptr);
}

//  One CMD53: 'count' bytes in byte mode (a count of 512 goes as 0), or 'count' blocks of the function's block size.

int Sdio::Extended(bool write, uint32_t function, uint32_t address, bool increment, bool blocks, uint32_t *buffer, uint32_t count)
{
    const uint32_t argument = (write ? ARGUMENT_WRITE : 0) | ArgumentFunction(function) | (blocks ? ARGUMENT_BLOCK_MODE : 0) |
                              (increment ? ARGUMENT_INCREMENT : 0) | ArgumentAddress(address) | (count & 0x1FF);
    uint32_t command = CMD_IO_RW_EXTENDED | (write ? 0 : CMD_READ);
    SdhciData data{buffer, count, 1};

    if (blocks)
    {
        data = SdhciData{buffer, block_size_[function], count};
        command |= (count > 1) ? (CMD_MULTI_BLOCK | CMD_BLOCK_COUNT) : 0;
    }

    const int result = host_->IssueCommand(command, argument, 1000, data);

    return (result != SDHCI_OK) ? result : CheckResponse();
}

int Sdio::Transfer(bool write, uint32_t function, uint32_t address, bool increment, uint32_t *buffer, uint32_t length)
{
    if ((function >= SDIO_FUNCTIONS) || ((length % 4) != 0) || (block_size_[function] == 0))
    {
        return SDHCI_FAILED;
    }

    const uint32_t block_size = block_size_[function];

    while (length >= block_size)
    {
        uint32_t blocks = length / block_size;

        blocks = (blocks > SDIO_MAX_BLOCKS) ? SDIO_MAX_BLOCKS : blocks;

        if (Extended(write, function, address, increment, true, buffer, blocks) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        buffer += blocks * block_size / 4;
        address += increment ? blocks * block_size : 0;
        length -= blocks * block_size;
    }

    return (length > 0) ? Extended(write, function, address, increment, false, buffer, length) : SDHCI_OK;
}

int Sdio::ReadBytes(uint32_t function, uint32_t address, uint32_t *buffer, uint32_t length)
{
    if ((length == 0) || (length > SDIO_MAX_BYTES) || ((length % 4) != 0))
    {
        return SDHCI_FAILED;
    }

    return Extended(false, function, address, true, false, buffer, length);
}

int Sdio::WriteBytes(uint32_t function, uint32_t address, const uint32_t *buffer, uint32_t length)
{
    if ((length == 0) || (length > SDIO_MAX_BYTES) || ((length % 4) != 0))
    {
        return SDHCI_FAILED;
    }

    return Extended(true, function, address, true, false, const_cast<uint32_t *>(buffer), length);
}

int Sdio::Read(uint32_t function, uint32_t address, bool increment, uint32_t *buffer, uint32_t length)
{
    return Transfer(false, function, address, increment, buffer, length);
}

int Sdio::Write(uint32_t function, uint32_t address, bool increment, const uint32_t *buffer, uint32_t length)
{
    return Transfer(true, function, address, increment, const_cast<uint32_t *>(buffer), length);
}

int Sdio::Abort(uint32_t function)
{
    return Write8(0, SDIO_CCCR_IO_ABORT, static_cast<uint8_t>(function));
}

int Sdio::DisableFunction(uint32_t function)
{
    uint8_t enabled;

    if ((Read8(0, SDIO_CCCR_IO_ENABLE, &enabled) != SDHCI_OK) ||
        (Write8(0, SDIO_CCCR_IO_ENABLE, static_cast<uint8_t>(enabled & ~(1u << function))) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    return SDHCI_OK;
}

int Sdio::EnableFunction(uint32_t function, uint32_t timeout_ms)
{
    uint8_t enabled;
    uint8_t ready;

    if ((Read8(0, SDIO_CCCR_IO_ENABLE, &enabled) != SDHCI_OK) ||
        (Write8(0, SDIO_CCCR_IO_ENABLE, static_cast<uint8_t>(enabled | (1u << function))) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    for (uint32_t waited = 0; waited <= timeout_ms; waited += READY_POLL_MS)
    {
        if ((Read8(0, SDIO_CCCR_IO_READY, &ready) == SDHCI_OK) && ((ready & (1u << function)) != 0))
        {
            return SDHCI_OK;
        }

        SdhciHost::SleepMs(READY_POLL_MS);
    }

    return SDHCI_FAILED;
}

int Sdio::SetBlockSize(uint32_t function, uint32_t size)
{
    const uint32_t fbr = function * 0x100 + 0x10;

    if ((Write8(0, fbr, static_cast<uint8_t>(size)) != SDHCI_OK) || (Write8(0, fbr + 1, static_cast<uint8_t>(size >> 8)) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    block_size_[function] = size;

    return SDHCI_OK;
}

int Sdio::OperatingConditions()
{
    if (host_->IssueCommand(CMD_IO_SEND_OP_COND, 0, 1000) != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    ocr_ = host_->Response(0);
    functions_ = OcrFunctions(ocr_);

    for (uint32_t attempt = 0; attempt < READY_ATTEMPTS; attempt++)
    {
        if (host_->IssueCommand(CMD_IO_SEND_OP_COND, ocr_ & OCR_3V2_3V4, 1000) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        if ((host_->Response(0) & OCR_READY) != 0)
        {
            ocr_ = host_->Response(0);
            return SDHCI_OK;
        }

        SdhciHost::SleepMs(READY_POLL_MS);
    }

    return SDHCI_FAILED;
}

int Sdio::UseFourDataLines()
{
    uint8_t bus;

    if ((Read8(0, SDIO_CCCR_BUS_INTERFACE, &bus) != SDHCI_OK) ||
        (Write8(0, SDIO_CCCR_BUS_INTERFACE, static_cast<uint8_t>((bus & ~BUS_WIDTH_MASK) | BUS_WIDTH_FOUR | CARD_DETECT_DISABLE)) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    host_->Write(SDHCI_CONTROL0, host_->Read(SDHCI_CONTROL0) | CONTROL0_FOUR_DATA_LINES);
    bus_width_ = 4;

    return SDHCI_OK;
}

//  The card first, then the host: high-speed timing and the clock up to 50 MHz.

int Sdio::UseClock(bool high_speed)
{
    uint8_t speed = 0;

    if (high_speed)
    {
        if (Read8(0, SDIO_CCCR_BUS_SPEED, &speed) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        high_speed = (speed & BUS_SPEED_SUPPORTS_HIGH) != 0;
    }

    if (!high_speed)
    {
        clock_hz_ = host_->ClockHz(SDHCI_CLOCK_DEFAULT_SPEED_HZ);
        return host_->SwitchClockRate(SDHCI_CLOCK_DEFAULT_SPEED_HZ);
    }

    if ((Write8(0, SDIO_CCCR_BUS_SPEED, static_cast<uint8_t>(speed | BUS_SPEED_ENABLE_HIGH)) != SDHCI_OK) ||
        (host_->UseHighSpeed() != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    clock_hz_ = host_->ClockHz(SDHCI_CLOCK_HIGH_SPEED_HZ);

    return SDHCI_OK;
}

int Sdio::Initialize(bool high_speed)
{
    relative_card_address_ = 0;
    bus_width_ = 1;
    clock_hz_ = SDHCI_CLOCK_SETUP_HZ;
    block_size_[0] = 0;
    block_size_[1] = 0;
    block_size_[2] = 0;

    if (host_->Reset() != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    //  The card interrupt arrives on DAT1, and stays off until EnableCardInterrupt().

    host_->Write(SDHCI_INT_MASK, INT_ALL & ~INT_CARD);
    SdhciHost::SleepMs(10);

    //  A card still selected by a driver that was killed answers the reset; a card fresh from power-on doesn't, and
    //      its timeout is cleared.

    if (host_->IssueCommand(CMD_IO_RW_DIRECT, ARGUMENT_WRITE | ArgumentAddress(SDIO_CCCR_IO_ABORT) | ABORT_RESET, 100) != SDHCI_OK)
    {
        host_->RecoverFromCommandTimeout();
    }

    SdhciHost::SleepMs(10);

    if ((host_->IssueCommand(CMD_GO_IDLE, 0, 1000) != SDHCI_OK) || (OperatingConditions() != SDHCI_OK) ||
        (host_->IssueCommand(CMD_SEND_RELATIVE_ADDR, 0, 1000) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    relative_card_address_ = host_->Response(0) >> 16;

    if ((host_->IssueCommand(CMD_SELECT_CARD, relative_card_address_ << 16, 1000) != SDHCI_OK) || (UseFourDataLines() != SDHCI_OK) ||
        (UseClock(high_speed) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    if ((SetBlockSize(1, FUNCTION1_BLOCK_SIZE) != SDHCI_OK) || (SetBlockSize(2, FUNCTION2_BLOCK_SIZE) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    return SDHCI_OK;
}

int Sdio::EnableCardInterrupt(uint8_t functions)
{
    if (Write8(0, SDIO_CCCR_INT_ENABLE, static_cast<uint8_t>(functions | 1u)) != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    host_->Write(SDHCI_INT_MASK, INT_ALL);
    host_->Write(SDHCI_INT_ENABLE, INT_CARD);

    return SDHCI_OK;
}

void Sdio::RearmCardInterrupt()
{
    host_->Write(SDHCI_INT_ENABLE, 0);
    host_->Write(SDHCI_INT_MASK, INT_ALL & ~INT_CARD);
    host_->Write(SDHCI_INT_MASK, INT_ALL);
    host_->Write(SDHCI_INT_ENABLE, INT_CARD);
}
