// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "sdhost_command.h"

#include "sdhci.h"

namespace
{
    constexpr uint32_t SDCMD_INDEX_MASK = 0x3F;
    constexpr uint32_t SDCDIV_MAX = 0x7FF;
    constexpr uint32_t SDEDM_FIFO_LEVEL_SHIFT = 4;
    constexpr uint32_t SDEDM_FIFO_LEVEL_MASK = 0x1F;
    constexpr uint32_t SDHOST_FIFO_WORDS = 16;
} // namespace

uint32_t SdhostCommandFor(uint32_t sdhci_command)
{
    uint32_t sdcmd = (sdhci_command >> 24) & SDCMD_INDEX_MASK;

    switch (sdhci_command & CMD_RESPONSE_MASK)
    {
    case CMD_RESPONSE_136:
        sdcmd |= SDCMD_LONG_RESPONSE;
        break;

    case CMD_RESPONSE_48_BUSY:
        sdcmd |= SDCMD_BUSYWAIT;
        break;

    case CMD_RESPONSE_48:
        break;

    default:
        sdcmd |= SDCMD_NO_RESPONSE;
        break;
    }

    if ((sdhci_command & CMD_DATA) != 0)
    {
        sdcmd |= ((sdhci_command & CMD_READ) != 0) ? SDCMD_READ : SDCMD_WRITE;
    }

    return sdcmd | SDCMD_NEW;
}

uint32_t SdhostFifoWords(uint32_t edm, bool write)
{
    const uint32_t level = (edm >> SDEDM_FIFO_LEVEL_SHIFT) & SDEDM_FIFO_LEVEL_MASK;

    if (!write)
    {
        return level;
    }

    return (level < SDHOST_FIFO_WORDS) ? SDHOST_FIFO_WORDS - level : 0;
}

SdhostTransferEnd SdhostTransferEndOf(uint32_t edm, bool write)
{
    const uint32_t fsm = edm & SDEDM_FSM_MASK;

    if ((fsm == SDEDM_IDENTMODE) || (fsm == SDEDM_DATAMODE))
    {
        return SdhostTransferEnd::IDLE;
    }

    //  A write also waits in WRITESTART1 before a block starts, with that block's words still in the FIFO.

    const bool waiting = write ? ((fsm == SDEDM_WRITESTART1) && (SdhostFifoWords(edm, true) == SDHOST_FIFO_WORDS))
                               : (fsm == SDEDM_READWAIT);

    return waiting ? SdhostTransferEnd::WAITING_FOR_MORE : SdhostTransferEnd::RUNNING;
}

uint32_t SdhostDivider(uint32_t base_hz, uint32_t target_hz)
{
    if ((target_hz == 0) || (base_hz <= target_hz))
    {
        return 0;
    }

    const uint64_t divider = (static_cast<uint64_t>(base_hz) + target_hz - 1) / target_hz - 2;

    return (divider > SDCDIV_MAX) ? SDCDIV_MAX : static_cast<uint32_t>(divider);
}