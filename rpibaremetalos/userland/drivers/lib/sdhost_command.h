// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The SDHOST controller's command translation: an SDHCI-encoded command (sdhci.h's CMD_* macros) becomes an SDCMD
//      value.  Pure arithmetic, so the host tests compile it as it is.

//  SDCMD (offset 0x00): index bits 5:0, and the response, data direction and start bits below.

#define SDCMD_READ               0x00000040u
#define SDCMD_WRITE              0x00000080u
#define SDCMD_LONG_RESPONSE      0x00000200u
#define SDCMD_NO_RESPONSE        0x00000400u
#define SDCMD_BUSYWAIT           0x00000800u
#define SDCMD_FAIL               0x00004000u
#define SDCMD_NEW                0x00008000u

//  SDHSTS (offset 0x20), write-1-to-clear.

#define SDHSTS_DATA_FLAG         0x00000001u
#define SDHSTS_FIFO_ERROR        0x00000008u
#define SDHSTS_CRC7              0x00000010u
#define SDHSTS_CRC16             0x00000020u
#define SDHSTS_CMD_TIME_OUT      0x00000040u
#define SDHSTS_REW_TIME_OUT      0x00000080u
#define SDHSTS_SDIO_IRPT         0x00000100u
#define SDHSTS_BLOCK_IRPT        0x00000200u
#define SDHSTS_BUSY_IRPT         0x00000400u

//  SDEDM (offset 0x34): the FSM in bits 3:0, and the FIFO thresholds.

#define SDEDM_FSM_MASK           0x0000000Fu
#define SDEDM_IDENTMODE          0x00000000u
#define SDEDM_DATAMODE           0x00000001u
#define SDEDM_READWAIT           0x00000004u
#define SDEDM_WRITESTART1        0x0000000Au
#define SDEDM_FORCE_DATA_MODE    (1u << 19)

//  SDHCFG (offset 0x38).

#define SDHCFG_REL_CMD_LINE      0x00000001u
#define SDHCFG_WIDE_INT_BUS      0x00000002u
#define SDHCFG_WIDE_EXT_BUS      0x00000004u
#define SDHCFG_SLOW_CARD         0x00000008u

//  The SDCMD value for an SDHCI-encoded command: the index in bits 5:0, the response and direction from its CMD_*
//      bits, and NEW always set.

uint32_t SdhostCommandFor(uint32_t sdhci_command);

//  The words the FIFO has for a read, or has room for in a write, from an SDEDM value.

uint32_t SdhostFifoWords(uint32_t edm, bool write);

//  Where a transfer whose last word has gone through the FIFO stands, from an SDEDM value.

typedef enum class SdhostTransferEnd : uint32_t
{
    RUNNING = 0,
    IDLE,
    WAITING_FOR_MORE //  over, but the FSM needs FORCE_DATA_MODE or it rejects the next command
} SdhostTransferEnd;

SdhostTransferEnd SdhostTransferEndOf(uint32_t edm, bool write);

//  The SDCDIV divider for 'target_hz' from a 'base_hz' core clock: SD clock = base / (divider + 2), so the divider
//      is max(0, ceil(base / target) - 2), capped at 0x7FF.

uint32_t SdhostDivider(uint32_t base_hz, uint32_t target_hz);