// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "sdhci.h"

#include "system_calls.h"

namespace
{
    constexpr uint64_t SPIN_US = 200;
    constexpr uint64_t POLL_SLEEP_US = 500;
    constexpr uint32_t SPEC_3_00 = 2;

    uint64_t Ticks()
    {
        uint64_t ticks;

        __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));

        return ticks;
    }

    uint64_t TicksPerMicrosecond()
    {
        uint64_t frequency;

        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

        return (frequency >= 1000000) ? frequency / 1000000 : 1;
    }

    bool TakesAnyDivider(uint64_t registers)
    {
        return ((DeviceRead32(registers + SDHCI_SLOT_STATUS_VERSION) >> 16) & 0xFF) >= SPEC_3_00;
    }
} // namespace

SdhciHost::SdhciHost(uint32_t device, uint64_t registers, uint32_t host_clock_hz)
    : registers_(registers),
      device_(device),
      clock_(host_clock_hz, TakesAnyDivider(registers)),
      ticks_per_us_(TicksPerMicrosecond())
{
}

uint32_t SdhciHost::Read(uint32_t offset) const
{
    return DeviceRead32(registers_ + offset);
}

void SdhciHost::Write(uint32_t offset, uint32_t value) const
{
    DeviceWrite32(registers_ + offset, value);
}

void SdHost::SleepMs(uint32_t milliseconds)
{
    sc_Sleep(static_cast<uint64_t>(milliseconds) * 1000);
}

//  As WaitFor, leaving the register's last value in 'value': every read traps, so callers don't read it again.

bool SdhciHost::WaitForValue(uint32_t offset, uint32_t mask, bool set, uint32_t timeout_ms, uint32_t &value) const
{
    const uint64_t start = Ticks();
    const uint64_t spin_end = start + (SPIN_US * ticks_per_us_);
    const uint64_t deadline = start + (static_cast<uint64_t>(timeout_ms) * 1000 * ticks_per_us_);

    for (;;)
    {
        value = Read(offset);

        if (((value & mask) != 0) == set)
        {
            return true;
        }

        const uint64_t now = Ticks();

        if (now >= deadline)
        {
            return false;
        }

        if (now >= spin_end)
        {
            sc_Sleep(POLL_SLEEP_US);
        }
    }
}

bool SdhciHost::WaitFor(uint32_t offset, uint32_t mask, bool set, uint32_t timeout_ms) const
{
    uint32_t value;

    return WaitForValue(offset, mask, set, timeout_ms, value);
}

void SdhciHost::TransferBlockBySingleAccesses(uint32_t *data, uint32_t words, bool write) const
{
    for (; words > 0; words--)
    {
        if (write)
        {
            Write(SDHCI_DATA, *data++);
        }
        else
        {
            *data++ = Read(SDHCI_DATA);
        }
    }
}

int SdhciHost::TransferBlock(uint32_t *data, uint32_t words, bool write)
{
    const uint32_t direction = write ? DEVICE_TRANSFER_TO_DEVICE : DEVICE_TRANSFER_TO_BUFFER;

    while ((words > 0) && !single_accesses_)
    {
        const uint32_t chunk = (words < DEVICE_TRANSFER_MAX_WORDS) ? words : DEVICE_TRANSFER_MAX_WORDS;
        const int result = sc_DeviceTransfer(device_, SDHCI_DATA, data, chunk, direction);

        if (result == DEVICE_NOT_SUPPORTED)
        {
            single_accesses_ = true;
            break;
        }

        if (result != DEVICE_SUCCESS)
        {
            return SDHCI_FAILED;
        }

        data += chunk;
        words -= chunk;
    }

    TransferBlockBySingleAccesses(data, words, write);

    return SDHCI_OK;
}

//  The command's done flag is cleared with the first block's ready, saving a register write.

int SdhciHost::TransferData(const SdhciData &data, uint32_t command)
{
    const bool write = (command & CMD_READ) == 0;
    const uint32_t ready = write ? INT_WRITE_READY : INT_READ_READY;
    uint32_t command_done = INT_COMMAND_DONE;
    uint32_t *next = data.buffer;

    for (uint32_t block = 0; block < data.blocks; block++)
    {
        uint32_t flags;

        WaitForValue(SDHCI_INT_FLAGS, ready | INT_ERROR, true, 2000, flags);

        Write(SDHCI_INT_FLAGS, ready | INT_ERROR | command_done);
        command_done = 0;

        if ((flags & (INT_ERROR_MASK | ready)) != ready)
        {
            return SDHCI_FAILED;
        }

        if (TransferBlock(next, data.block_size / 4, write) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        next += data.block_size / 4;
    }

    return SDHCI_OK;
}

bool SdhciHost::ResetLines(uint32_t lines) const
{
    Write(SDHCI_CONTROL1, Read(SDHCI_CONTROL1) | lines);

    return WaitFor(SDHCI_CONTROL1, lines, false, 10000);
}

void SdhciHost::ResetCommandAndDataLines() const
{
    ResetLines(CONTROL1_RESET_COMMAND | CONTROL1_RESET_DATA);

    //  Not the card interrupt: read-only in the standard, but a controller that latches it would lose one.

    Write(SDHCI_INT_FLAGS, INT_ALL & ~INT_CARD);
}

void SdhciHost::AbortDataTransfer(uint32_t command)
{
    transfer_aborts_++;

    ResetCommandAndDataLines();

    if (aborter_ != nullptr)
    {
        aborter_->AbortTransfer(command);
    }
}

int SdhciHost::IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms)
{
    return Issue(command, argument, timeout_ms, nullptr);
}

int SdhciHost::IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData &data)
{
    return Issue(command, argument, timeout_ms, &data);
}

int SdhciHost::RecoverFromCommandTimeout() const
{
    if (!ResetLines(CONTROL1_RESET_COMMAND))
    {
        return SDHCI_FAILED;
    }

    Write(SDHCI_INT_FLAGS, INT_COMMAND_TIMEOUT);

    return SDHCI_OK;
}

int SdhciHost::Reset() const
{
    SoftwareReset();

    if (!WaitFor(SDHCI_CONTROL1, CONTROL1_RESET_ALL, false, 2000))
    {
        return SDHCI_FAILED;
    }

    ApplyBusPower();

    //  A card starts again at default speed, whatever the last driver left.

    Write(SDHCI_CONTROL0, Read(SDHCI_CONTROL0) & ~CONTROL0_HIGH_SPEED);

    if (SetupClock() != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    Write(SDHCI_INT_ENABLE, 0);
    Write(SDHCI_INT_FLAGS, INT_ALL);
    Write(SDHCI_INT_MASK, INT_ALL);

    return SDHCI_OK;
}

int SdhciHost::SwitchClockRate(uint32_t target_hz) const
{
    const uint32_t divider = clock_.DividerField(target_hz);

    if (!WaitFor(SDHCI_STATUS, STATUS_COMMAND_INHIBIT | STATUS_DATA_INHIBIT, false, 1000))
    {
        return SDHCI_FAILED;
    }

    const uint32_t stopped = Read(SDHCI_CONTROL1) & ~CONTROL1_CLOCK_ENABLE;

    Write(SDHCI_CONTROL1, stopped);
    SleepMs(5);

    const uint32_t switched = (stopped & 0xFFFF003F) | divider;

    Write(SDHCI_CONTROL1, switched);

    if (!WaitFor(SDHCI_CONTROL1, CONTROL1_CLOCK_STABLE, true, 2000))
    {
        return SDHCI_FAILED;
    }

    Write(SDHCI_CONTROL1, switched | CONTROL1_CLOCK_ENABLE);
    SleepMs(20);

    return SDHCI_OK;
}

uint32_t SdhciHost::ClockHz(uint32_t target_hz) const
{
    return clock_.Hz(target_hz);
}

int SdhciHost::UseHighSpeed() const
{
    Write(SDHCI_CONTROL0, Read(SDHCI_CONTROL0) | CONTROL0_HIGH_SPEED);

    return SwitchClockRate(SDHCI_CLOCK_HIGH_SPEED_HZ);
}

void SdhciHost::UseFourDataLines() const
{
    Write(SDHCI_CONTROL0, Read(SDHCI_CONTROL0) | CONTROL0_FOUR_DATA_LINES);
}

void SdhciHost::MaskCardInterrupt() const
{
    Write(SDHCI_INT_MASK, Read(SDHCI_INT_MASK) & ~INT_CARD);
}

void SdhciHost::ClearInterruptFlags() const
{
    Write(SDHCI_INT_FLAGS, INT_ALL);
}

char *SdhciHost::DescribeRegisters(char *next) const
{
    static const char hex[] = "0123456789abcdef";

    for (const char *label = "control2 "; *label != 0; label++)
    {
        *next++ = *label;
    }

    const uint32_t control2 = Read(SDHCI_CONTROL2);

    for (int shift = 28; shift >= 0; shift -= 4)
    {
        *next++ = hex[(control2 >> shift) & 0xF];
    }

    return next;
}

int SdhciHost::Issue(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData *data)
{
    const bool has_data = (command & CMD_DATA) != 0;

    error_flags_ = 0;

    if (has_data != (data != nullptr))
    {
        return SDHCI_FAILED;
    }

    if (has_data && ((data->blocks > 0xFFFF) || (data->block_size == 0) || ((data->block_size % 4) != 0)))
    {
        return SDHCI_FAILED;
    }

    Write(SDHCI_BLOCK_SIZE_COUNT, has_data ? (data->block_size | (data->blocks << 16)) : 0);
    Write(SDHCI_ARG1, argument);
    Write(SDHCI_COMMAND, command);

    uint32_t flags;

    if (!WaitForValue(SDHCI_INT_FLAGS, INT_ERROR | INT_COMMAND_DONE, true, timeout_ms, flags))
    {
        return SDHCI_FAILED;
    }

    if ((flags & (INT_ERROR_MASK | INT_COMMAND_DONE)) != INT_COMMAND_DONE)
    {
        Write(SDHCI_INT_FLAGS, INT_ERROR_MASK | INT_COMMAND_DONE);
        error_flags_ = flags & INT_ERROR_MASK;
        return SDHCI_ERROR_WITH_FLAGS;
    }

    if (!has_data)
    {
        Write(SDHCI_INT_FLAGS, INT_ERROR_MASK | INT_COMMAND_DONE);
    }

    switch (command & CMD_RESPONSE_MASK)
    {
    case CMD_RESPONSE_48:
    case CMD_RESPONSE_48_BUSY:
        response_[0] = Read(SDHCI_RESPONSE0);
        break;

    case CMD_RESPONSE_136:
        response_[0] = Read(SDHCI_RESPONSE0);
        response_[1] = Read(SDHCI_RESPONSE1);
        response_[2] = Read(SDHCI_RESPONSE2);
        response_[3] = Read(SDHCI_RESPONSE3);
        break;
    }

    if (has_data && (TransferData(*data, command) != SDHCI_OK))
    {
        AbortDataTransfer(command);
        return SDHCI_FAILED;
    }

    if (((command & CMD_RESPONSE_MASK) == CMD_RESPONSE_48_BUSY) || has_data)
    {
        if (!WaitForValue(SDHCI_INT_FLAGS, INT_ERROR | INT_DATA_DONE, true, 2000, flags))
        {
            Write(SDHCI_INT_FLAGS, INT_ERROR_MASK | INT_DATA_DONE);

            if (has_data)
            {
                AbortDataTransfer(command);
            }

            return SDHCI_FAILED;
        }

        Write(SDHCI_INT_FLAGS, INT_ERROR_MASK | INT_DATA_DONE);

        //  A command timeout beside data done passes, as it always has with these controllers.

        const uint32_t outcome = flags & (INT_ERROR_MASK | INT_DATA_DONE);

        if ((outcome != INT_DATA_DONE) && (outcome != (INT_COMMAND_TIMEOUT | INT_DATA_DONE)))
        {
            if (has_data)
            {
                AbortDataTransfer(command);
            }

            error_flags_ = flags & INT_ERROR_MASK;
            return SDHCI_ERROR_WITH_FLAGS;
        }
    }

    return SDHCI_OK;
}

int SdhciHost::SetupClock() const
{
    Write(SDHCI_CONTROL2, 0);

    uint32_t control1 = Read(SDHCI_CONTROL1);

    control1 |= CONTROL1_CLOCK_INTERNAL_ENABLE;
    control1 |= clock_.DividerField(SDHCI_CLOCK_SETUP_HZ);
    control1 &= ~CONTROL1_DATA_TIMEOUT_MASK;
    control1 |= CONTROL1_DATA_TIMEOUT;

    Write(SDHCI_CONTROL1, control1);

    if (!WaitFor(SDHCI_CONTROL1, CONTROL1_CLOCK_STABLE, true, 2000))
    {
        return SDHCI_FAILED;
    }

    SleepMs(30);

    Write(SDHCI_CONTROL1, Read(SDHCI_CONTROL1) | CONTROL1_CLOCK_ENABLE);

    SleepMs(30);

    return SDHCI_OK;
}

void SdhciHost::SoftwareReset() const
{
    Write(SDHCI_CONTROL1, CONTROL1_RESET_HOST);
}

//  Without this an SDHCI 3.0 part leaves the bus unpowered, and CMD0 is never driven.

void SdhciHost::ApplyBusPower() const
{
    Write(SDHCI_CONTROL0, Read(SDHCI_CONTROL0) | CONTROL0_BUS_POWER_3V3);
    SleepMs(3);
}
