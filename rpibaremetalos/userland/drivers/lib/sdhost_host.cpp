// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "sdhost_host.h"

#include "sdhci.h"
#include "sdhost_command.h"
#include "system_calls.h"

namespace
{
    //  SDCMD, SDARG, SDCDIV, SDRSP0..3, SDHSTS, SDVDD, SDEDM, SDHCFG, SDHBCT, SDDATA, SDHBLC.

    constexpr uint32_t SDCMD = 0x00;
    constexpr uint32_t SDARG = 0x04;
    constexpr uint32_t SDTOUT = 0x08;
    constexpr uint32_t SDCDIV = 0x0C;
    constexpr uint32_t SDRSP0 = 0x10;
    constexpr uint32_t SDHSTS = 0x20;
    constexpr uint32_t SDVDD = 0x30;
    constexpr uint32_t SDEDM = 0x34;
    constexpr uint32_t SDHCFG = 0x38;
    constexpr uint32_t SDHBCT = 0x3C;
    constexpr uint32_t SDDATA = 0x40;
    constexpr uint32_t SDHBLC = 0x50;

    constexpr uint32_t SDCMD_NEW_TIMEOUT_MS = 2000;
    constexpr uint32_t DATA_FLAG_TIMEOUT_MS = 2000;
    constexpr uint32_t BUSY_TIMEOUT_MS = 2000;

    constexpr uint32_t SDEDM_FSM_MASK = 0xF;
    constexpr uint32_t SDEDM_FIFO_LEVEL_SHIFT = 4;
    constexpr uint32_t SDEDM_FIFO_LEVEL_MASK = 0x1F;
    constexpr uint32_t SDEDM_READ_THRESHOLD_SHIFT = 14;
    constexpr uint32_t SDEDM_WRITE_THRESHOLD_SHIFT = 9;
    constexpr uint32_t SDEDM_THRESHOLD = 4;
    constexpr uint32_t SDEDM_THRESHOLDS_MASK = (0x1F << 9) | (0x1F << 14);
    constexpr uint32_t SDHOST_FIFO_WORDS = 16;

    constexpr uint32_t SDHCFG_SDIO_IRPT_EN = 0x20;

    //  Every status bit but DATA_FLAG: the data flag marks the FIFO group a transfer waits for, and it is raised per
    //      group as the data moves, so clearing it after a command would strand the transfer's wait.

    constexpr uint32_t SDHSTS_ERROR_BITS = SDHSTS_FIFO_ERROR | SDHSTS_CRC7 | SDHSTS_CRC16 | SDHSTS_CMD_TIME_OUT |
                                           SDHSTS_REW_TIME_OUT | SDHSTS_SDIO_IRPT | SDHSTS_BLOCK_IRPT |
                                           SDHSTS_BUSY_IRPT;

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
} // namespace

SdhostHost::SdhostHost(uint32_t device, uint64_t registers, uint32_t host_clock_hz)
    : registers_(registers),
      device_(device),
      host_clock_hz_(host_clock_hz)
{
}

uint32_t SdhostHost::Read(uint32_t offset) const
{
    return DeviceRead32(registers_ + offset);
}

void SdhostHost::Write(uint32_t offset, uint32_t value) const
{
    DeviceWrite32(registers_ + offset, value);
}

//  The page is allowed, so these are plain loads and stores; the waits poll like SdhciHost's, briefly at full speed
//      and then sleeping between polls.

bool SdhostHost::WaitFor(uint32_t offset, uint32_t mask, bool set, uint32_t timeout_ms) const
{
    const uint64_t ticks_per_us = TicksPerMicrosecond();
    const uint64_t start = Ticks();
    const uint64_t spin_end = start + (200 * ticks_per_us);
    const uint64_t deadline = start + (static_cast<uint64_t>(timeout_ms) * 1000 * ticks_per_us);

    for (;;)
    {
        if (((Read(offset) & mask) != 0) == set)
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
            sc_Sleep(500);
        }
    }
}

int SdhostHost::IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms)
{
    return Issue(command, argument, timeout_ms, nullptr);
}

int SdhostHost::IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData &data)
{
    return Issue(command, argument, timeout_ms, &data);
}

int SdhostHost::Issue(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData *data)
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

    if (!WaitFor(SDCMD, SDCMD_NEW, false, SDCMD_NEW_TIMEOUT_MS))
    {
        return SDHCI_FAILED;
    }

    //  The command register's direction bits are latched until the next command, and the block-count write arms a
    //      transfer with whatever they hold: clear them first, or the previous transfer's direction pushes stale
    //      data through the FIFO.

    Write(SDCMD, 0);

    if (has_data)
    {
        //  A DATA_FLAG left from an earlier transfer would let the first group's wait pass before its data arrived.

        Write(SDHSTS, SDHSTS_DATA_FLAG);

        Write(SDHBCT, data->block_size);
        Write(SDHBLC, data->blocks);
    }

    Write(SDARG, argument);
    Write(SDCMD, SdhostCommandFor(command));

    if (!WaitFor(SDCMD, SDCMD_NEW, false, timeout_ms))
    {
        return SDHCI_FAILED;
    }

    const uint32_t status = Read(SDHSTS);

    if ((Read(SDCMD) & SDCMD_FAIL) != 0)
    {
        Write(SDHSTS, status & SDHSTS_ERROR_BITS);

        if ((status & SDHSTS_CMD_TIME_OUT) != 0)
        {
            error_flags_ = INT_COMMAND_TIMEOUT;
            return SDHCI_ERROR_WITH_FLAGS;
        }

        error_flags_ = status & (SDHSTS_CRC7 | SDHSTS_CRC16 | SDHSTS_REW_TIME_OUT);
        return SDHCI_ERROR_WITH_FLAGS;
    }

    Write(SDHSTS, status & SDHSTS_ERROR_BITS);

    switch (command & CMD_RESPONSE_MASK)
    {
    case CMD_RESPONSE_48:
    case CMD_RESPONSE_48_BUSY:
        response_[0] = Read(SDRSP0);
        break;

    case CMD_RESPONSE_136:
        response_[0] = Read(SDRSP0);
        response_[1] = Read(SDRSP0 + 4);
        response_[2] = Read(SDRSP0 + 8);
        response_[3] = Read(SDRSP0 + 12);
        break;
    }

    if (has_data && (TransferData(*data, command) != SDHCI_OK))
    {
        AbortDataTransfer(command);
        return SDHCI_FAILED;
    }

    //  A busy response needs no wait: the command is done when SDCMD.NEW clears, and the busy interrupt is raised
    //      only when SDHCFG enables it, which the bring-up leaves clear.

    if (((command & CMD_AUTO_CMD12) != 0) && has_data)
    {
        //  SDHOST does not send CMD12 by itself after a multi-block transfer.

        if (IssueCommand(CMD_INDEX(12) | CMD_RESPONSE_48_BUSY | CMD_CRC, 0, BUSY_TIMEOUT_MS) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }
    }

    return SDHCI_OK;
}

int SdhostHost::TransferData(const SdhciData &data, uint32_t command)
{
    const bool write = (command & CMD_READ) == 0;
    const uint32_t words = data.block_size / 4;
    const uint32_t groups = (words + 3) / 4; //  a transfer shorter than a word group, like the 8-byte SCR, is one
    uint32_t *next = data.buffer;

    for (uint32_t block = 0; block < data.blocks; block++)
    {
        for (uint32_t group = 0; group < groups; group++)
        {
            if (!WaitFor(SDHSTS, SDHSTS_DATA_FLAG, true, DATA_FLAG_TIMEOUT_MS))
            {
                return SDHCI_FAILED;
            }

            const uint32_t count = ((group == groups - 1) && ((words % 4) != 0)) ? (words % 4) : 4;

            if (write)
            {
                for (uint32_t word = 0; word < count; word++)
                {
                    Write(SDDATA, *next++);
                }
            }
            else
            {
                for (uint32_t word = 0; word < count; word++)
                {
                    *next++ = Read(SDDATA);
                }
            }
        }
    }

    ApplyFsmRule();

    return SDHCI_OK;
}

//  After a data transfer the FSM is left in its data state; FORCE_DATA_MODE returns it, or the next command is
//      rejected.

void SdhostHost::ApplyFsmRule() const
{
    const uint32_t edm = Read(SDEDM);
    const uint32_t fsm = edm & SDEDM_FSM_MASK;

    if ((fsm == SDEDM_READWAIT) || (fsm == SDEDM_WRITESTART1))
    {
        Write(SDEDM, edm | SDEDM_FORCE_DATA_MODE);
    }
}

void SdhostHost::AbortDataTransfer(uint32_t command)
{
    transfer_aborts_++;

    //  Zero the block count first: it stops the data engine, so the drain below empties the FIFO rather than
    //      racing a card still sending.

    Write(SDHBLC, 0);
    ResetCommandAndDataLines();
    DrainFifo();

    if (aborter_ != nullptr)
    {
        aborter_->AbortTransfer(command);
    }
}

//  A transfer cut short leaves its words in the FIFO: the next transfer's first group would read them, or, with the
//      FIFO full, never be pushed at all.  SDEDM's FIFO count says how many there are; reading SDDATA pops one.

void SdhostHost::DrainFifo() const
{
    for (uint32_t word = 0; word < SDHOST_FIFO_WORDS; word++)
    {
        if (((Read(SDEDM) >> SDEDM_FIFO_LEVEL_SHIFT) & SDEDM_FIFO_LEVEL_MASK) == 0)
        {
            return;
        }

        (void)Read(SDDATA);
    }
}

void SdhostHost::ResetCommandAndDataLines() const
{
    //  SDHOST has no line-reset register: the FSM rule and a fresh command are what recovery means here.

    ApplyFsmRule();
}

int SdhostHost::RecoverFromCommandTimeout() const
{
    const uint32_t status = Read(SDHSTS);

    Write(SDHSTS, status & SDHSTS_ERROR_BITS);

    return SDHCI_OK;
}

int SdhostHost::Reset() const
{
    Write(SDVDD, 0);

    Write(SDCMD, 0);
    Write(SDARG, 0);
    Write(SDCDIV, 0);
    Write(SDHCFG, 0);
    Write(SDHBCT, 0);
    Write(SDHBLC, 0);
    Write(SDTOUT, 0xF00000);
    Write(SDHSTS, SDHSTS_ERROR_BITS);

    DrainFifo();

    uint32_t edm = Read(SDEDM);

    edm &= ~SDEDM_THRESHOLDS_MASK;
    edm |= (SDEDM_THRESHOLD << SDEDM_READ_THRESHOLD_SHIFT) | (SDEDM_THRESHOLD << SDEDM_WRITE_THRESHOLD_SHIFT);

    Write(SDEDM, edm);

    SleepMs(10);

    Write(SDVDD, 1);

    SleepMs(10);

    Write(SDHCFG, SDHCFG_REL_CMD_LINE | SDHCFG_WIDE_INT_BUS | SDHCFG_SLOW_CARD);

    Write(SDCDIV, 0x7FF); //  the slowest clock until the card is identified

    return SDHCI_OK;
}

int SdhostHost::SwitchClockRate(uint32_t target_hz) const
{
    Write(SDCDIV, SdhostDivider(host_clock_hz_, target_hz));

    SleepMs(5);

    return SDHCI_OK;
}

uint32_t SdhostHost::ClockHz(uint32_t target_hz) const
{
    const uint32_t divider = SdhostDivider(host_clock_hz_, target_hz);

    return host_clock_hz_ / (divider + 2);
}

int SdhostHost::UseHighSpeed() const
{
    //  SDHOST has no high-speed timing register; the clock up to 50 MHz is all the host's half.

    return SwitchClockRate(SDHCI_CLOCK_HIGH_SPEED_HZ);
}

void SdhostHost::UseFourDataLines() const
{
    Write(SDHCFG, Read(SDHCFG) | SDHCFG_WIDE_EXT_BUS);
}

void SdhostHost::MaskCardInterrupt() const
{
    //  SDHCFG's SDIO_IRPT_EN stays clear: the card interrupt is never enabled.

    Write(SDHCFG, Read(SDHCFG) & ~SDHCFG_SDIO_IRPT_EN);
}

void SdhostHost::ClearInterruptFlags() const
{
    Write(SDHSTS, SDHSTS_ERROR_BITS);
}

char *SdhostHost::DescribeRegisters(char *next) const
{
    static const char hex[] = "0123456789abcdef";

    for (const char *label = "sdhcfg "; *label != 0; label++)
    {
        *next++ = *label;
    }

    const uint32_t sdhcfg = Read(SDHCFG);

    for (int shift = 28; shift >= 0; shift -= 4)
    {
        *next++ = hex[(sdhcfg >> shift) & 0xF];
    }

    return next;
}