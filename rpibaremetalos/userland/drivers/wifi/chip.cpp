// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.
//
// Adapted from OpenBSD's sys/dev/ic/bwfm.c, which carries this notice:
//
// Copyright (c) 2010-2016 Broadcom Corporation
// Copyright (c) 2016,2017 Patrick Wildt <patrick@blueri.se>
//
// Permission to use, copy, modify, and/or distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

#include "chip.h"

#include "system_calls.h"

//  Each core's wrapper.

#define WRAPPER_IOCTL                   0x0408
#define WRAPPER_RESET_CONTROL           0x0800

#define IOCTL_CLOCK                     0x0001
#define IOCTL_FORCE_GATED_CLOCKS        0x0002
#define IOCTL_CR4_CPU_HALT              0x0020
#define IOCTL_D11_PHY_CLOCK_ENABLE      0x0004
#define IOCTL_D11_PHY_RESET             0x0008
#define RESET_CONTROL_RESET             0x0001

//  Chipcommon, the PMU, and the CR4's own registers.

#define CHIPCOMMON_CAPABILITIES         0x0004
#define CHIPCOMMON_CAPABILITIES_EXT     0x00AC
#define CAPABILITIES_PMU                0x10000000
#define CAPABILITIES_EXT_AOB            0x00000040
#define PMU_CAPABILITIES                0x0604
#define PMU_CHIP_CONTROL_ADDRESS        0x0650
#define PMU_CHIP_CONTROL_DATA           0x0654

#define CR4_CAPABILITIES                0x0004
#define CR4_BANK_INDEX                  0x0040
#define CR4_BANK_INFO                   0x0044
#define CR4_BANKS_A(capabilities)       ((capabilities) & 0xF)
#define CR4_BANKS_B(capabilities)       (((capabilities) >> 4) & 0xF)
#define BANK_INFO_SIZE(info)            ((info) & 0x7F)
#define BANK_INFO_1K_BLOCKS             0x200

#define SDIO_INT_STATUS                 0x0020

#define DISABLE_POLLS                   300
#define RESET_POLLS                     50
#define RESET_POLL_US                   60

static int Read(Chip *chip, uint32_t address, uint32_t *value)
{
    return BackplaneRead32(chip->backplane, address, value);
}

static int Write(Chip *chip, uint32_t address, uint32_t value)
{
    return BackplaneWrite32(chip->backplane, address, value);
}

const ChipCore *ChipFindCore(const Chip *chip, uint32_t id, uint32_t index)
{
    for (uint32_t i = 0; i < chip->core_count; i++)
    {
        if ((chip->cores[i].id == id) && (index-- == 0))
        {
            return &chip->cores[i];
        }
    }

    return 0;
}

int ChipCoreDisable(Chip *chip, const ChipCore *core, uint32_t prereset, uint32_t reset)
{
    uint32_t value;

    if (Read(chip, core->wrapper + WRAPPER_RESET_CONTROL, &value) != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    if ((value & RESET_CONTROL_RESET) == 0)
    {
        if ((Write(chip, core->wrapper + WRAPPER_IOCTL, prereset | IOCTL_FORCE_GATED_CLOCKS | IOCTL_CLOCK) != SDHCI_OK) ||
            (Read(chip, core->wrapper + WRAPPER_IOCTL, &value) != SDHCI_OK) ||
            (Write(chip, core->wrapper + WRAPPER_RESET_CONTROL, RESET_CONTROL_RESET) != SDHCI_OK))
        {
            return SDHCI_FAILED;
        }

        sc_Sleep(20);

        for (uint32_t poll = 0; poll < DISABLE_POLLS; poll++)
        {
            if ((Read(chip, core->wrapper + WRAPPER_RESET_CONTROL, &value) == SDHCI_OK) && (value == RESET_CONTROL_RESET))
            {
                break;
            }
        }
    }

    if ((Write(chip, core->wrapper + WRAPPER_IOCTL, reset | IOCTL_FORCE_GATED_CLOCKS | IOCTL_CLOCK) != SDHCI_OK) ||
        (Read(chip, core->wrapper + WRAPPER_IOCTL, &value) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    return SDHCI_OK;
}

int ChipCoreReset(Chip *chip, const ChipCore *core, uint32_t prereset, uint32_t reset, uint32_t postreset)
{
    uint32_t value;

    if (ChipCoreDisable(chip, core, prereset, reset) != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    for (uint32_t poll = 0; poll < RESET_POLLS; poll++)
    {
        if (Read(chip, core->wrapper + WRAPPER_RESET_CONTROL, &value) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        if ((value & RESET_CONTROL_RESET) == 0)
        {
            break;
        }

        Write(chip, core->wrapper + WRAPPER_RESET_CONTROL, 0);
        sc_Sleep(RESET_POLL_US);
    }

    if ((Write(chip, core->wrapper + WRAPPER_IOCTL, postreset | IOCTL_CLOCK) != SDHCI_OK) ||
        (Read(chip, core->wrapper + WRAPPER_IOCTL, &value) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    return SDHCI_OK;
}

int ChipSetPassive(Chip *chip)
{
    const ChipCore *cr4 = ChipFindCore(chip, CORE_ARM_CR4, 0);
    const ChipCore *d11;
    uint32_t ioctl;

    if ((cr4 == 0) || (Read(chip, cr4->wrapper + WRAPPER_IOCTL, &ioctl) != SDHCI_OK) ||
        (ChipCoreReset(chip, cr4, ioctl & IOCTL_CR4_CPU_HALT, IOCTL_CR4_CPU_HALT, IOCTL_CR4_CPU_HALT) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    for (uint32_t i = 0; (d11 = ChipFindCore(chip, CORE_80211, i)) != 0; i++)
    {
        if (ChipCoreDisable(chip, d11, IOCTL_D11_PHY_RESET | IOCTL_D11_PHY_CLOCK_ENABLE, IOCTL_D11_PHY_CLOCK_ENABLE) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }
    }

    return SDHCI_OK;
}

int ChipSetActive(Chip *chip, uint32_t reset_vector)
{
    const ChipCore *cr4 = ChipFindCore(chip, CORE_ARM_CR4, 0);
    const ChipCore *sdio = ChipFindCore(chip, CORE_SDIO_DEVICE, 0);

    if ((cr4 == 0) || (sdio == 0) || (Write(chip, sdio->base + SDIO_INT_STATUS, 0xFFFFFFFFu) != SDHCI_OK) ||
        (BackplaneWriteMemory(chip->backplane, 0, &reset_vector, sizeof(reset_vector)) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    return ChipCoreReset(chip, cr4, IOCTL_CR4_CPU_HALT, 0, 0);
}

//  The CR4's tightly coupled memory, bank by bank.

static int TcmRamSize(Chip *chip, const ChipCore *cr4, uint32_t *size)
{
    uint32_t capabilities;
    uint32_t info;

    *size = 0;

    if (Read(chip, cr4->base + CR4_CAPABILITIES, &capabilities) != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    const uint32_t banks = CR4_BANKS_A(capabilities) + CR4_BANKS_B(capabilities);

    for (uint32_t bank = 0; bank < banks; bank++)
    {
        if ((Write(chip, cr4->base + CR4_BANK_INDEX, bank) != SDHCI_OK) || (Read(chip, cr4->base + CR4_BANK_INFO, &info) != SDHCI_OK))
        {
            return SDHCI_FAILED;
        }

        *size += (BANK_INFO_SIZE(info) + 1) * (((info & BANK_INFO_1K_BLOCKS) != 0) ? 1024 : 8192);
    }

    return SDHCI_OK;
}

//  Chipcommon from rev 35 has an always-on block with its own PMU core; earlier ones hold the PMU themselves.

static int FindPmu(Chip *chip)
{
    const ChipCore *chipcommon = ChipFindCore(chip, CORE_CHIPCOMMON, 0);
    uint32_t capabilities;
    uint32_t capabilities_ext;
    uint32_t pmu_capabilities;

    if ((chipcommon == 0) || (Read(chip, chipcommon->base + CHIPCOMMON_CAPABILITIES, &capabilities) != SDHCI_OK) ||
        (Read(chip, chipcommon->base + CHIPCOMMON_CAPABILITIES_EXT, &capabilities_ext) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    const ChipCore *pmu = ChipFindCore(chip, CORE_PMU, 0);

    chip->pmu = ((chipcommon->revision >= 35) && ((capabilities_ext & CAPABILITIES_EXT_AOB) != 0) && (pmu != 0)) ? pmu : chipcommon;
    chip->pmu_revision = 0;

    if ((capabilities & CAPABILITIES_PMU) != 0)
    {
        if (Read(chip, chip->pmu->base + PMU_CAPABILITIES, &pmu_capabilities) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        chip->pmu_revision = pmu_capabilities & 0xFF;
    }

    return SDHCI_OK;
}

int ChipAttach(Chip *chip, Backplane *backplane)
{
    uint32_t id;
    uint32_t erom;

    chip->backplane = backplane;
    chip->core_count = 0;

    if ((Read(chip, CHIP_BASE + CHIP_ID_REGISTER, &id) != SDHCI_OK) || (CHIP_INTERCONNECT(id) != CHIP_INTERCONNECT_AI) ||
        (Read(chip, CHIP_BASE + CHIP_EROM_POINTER, &erom) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    const int count = ScanEnumerationRom(BackplaneReader32, backplane, erom, chip->cores, CHIP_MAX_CORES);

    if (count <= 0)
    {
        return SDHCI_FAILED;
    }

    chip->id = CHIP_ID(id);
    chip->revision = CHIP_REVISION(id);
    chip->core_count = (uint32_t)count;

    const ChipCore *cr4 = ChipFindCore(chip, CORE_ARM_CR4, 0);

    if ((cr4 == 0) || (ChipFindCore(chip, CORE_SDIO_DEVICE, 0) == 0) || (chip->id != CHIP_ID_43455))
    {
        return SDHCI_FAILED;
    }

    chip->ram_base = 0x198000;

    if ((TcmRamSize(chip, cr4, &chip->ram_size) != SDHCI_OK) || (chip->ram_size == 0) || (FindPmu(chip) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    return SDHCI_OK;
}

int ChipSaveRestoreCapable(Chip *chip, int *capable)
{
    uint32_t value;

    *capable = 0;

    //  The 43455's rule; other chips have their own.

    if ((chip->pmu_revision < 17) || (chip->id != CHIP_ID_43455))
    {
        return SDHCI_OK;
    }

    if ((Write(chip, chip->pmu->base + PMU_CHIP_CONTROL_ADDRESS, 3) != SDHCI_OK) ||
        (Read(chip, chip->pmu->base + PMU_CHIP_CONTROL_DATA, &value) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    *capable = (value & (1u << 2)) != 0;

    return SDHCI_OK;
}
