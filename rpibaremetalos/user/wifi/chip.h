// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The chip's cores on its AI backplane: holding them in reset and releasing them, the ARM Cortex-R4 that runs the
//      firmware, and the RAM the firmware loads into.  Adapted from OpenBSD's bwfm.c (chip.cpp carries its notice).

#include <stdint.h>

#include "backplane.h"
#include "chip_erom.h"

#define CHIP_MAX_CORES                  16

#define CHIP_ID_43455                   0x4345

typedef struct Chip
{
    Backplane *backplane;
    uint32_t id;
    uint32_t revision;
    uint32_t core_count;
    ChipCore cores[CHIP_MAX_CORES];
    uint32_t ram_base;                  //  where the firmware goes
    uint32_t ram_size;
    uint32_t pmu_revision;
    const ChipCore *pmu;                //  the PMU core, or chipcommon on chips without one
} Chip;

//  The 'index'th core with 'id', or null.

const ChipCore *ChipFindCore(const Chip *chip, uint32_t id, uint32_t index);

//  Reads the chip's ID and scans its cores; then finds its RAM and its PMU.  SDHCI_FAILED for a chip this driver
//      can't load: one without a Cortex-R4, or a RAM base it doesn't know.

int ChipAttach(Chip *chip, Backplane *backplane);

int ChipCoreDisable(Chip *chip, const ChipCore *core, uint32_t prereset, uint32_t reset);
int ChipCoreReset(Chip *chip, const ChipCore *core, uint32_t prereset, uint32_t reset, uint32_t postreset);

//  Halts the CR4 and holds the 802.11 cores in reset, so the firmware can be written into RAM.

int ChipSetPassive(Chip *chip);

//  Clears the SDIO core's interrupts, writes the reset vector to address 0 and releases the CR4.

int ChipSetActive(Chip *chip, uint32_t reset_vector);

//  Whether the chip keeps its state across sleep (save/restore), which changes how its clocks are requested.

int ChipSaveRestoreCapable(Chip *chip, int *capable);
