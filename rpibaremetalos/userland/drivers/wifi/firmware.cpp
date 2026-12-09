// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.
//
// Adapted from bwfm_sdio_attach(), bwfm_sdio_preinit() and bwfm_sdio_load_microcode() in OpenBSD's
// sys/dev/sdmmc/if_bwfm_sdio.c, which carries this notice:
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

#include "firmware.h"

#include "system_calls.h"

//  Vendor CCCR registers, function 1 registers and SDIO core registers.

#define CCCR_CARD_CAPABILITY            0xF0
#define CARD_CAPABILITY_CMD14           0x06    /* CMD14 supported, and its extension */
#define CCCR_CARD_CONTROL               0xF1
#define CARD_CONTROL_WLAN_RESET         0x02

#define F1_WATERMARK                    0x10008
#define F1_CHIP_CLOCK_CSR               0x1000E
#define F1_WAKEUP_CONTROL               0x1001E
#define F1_SLEEP_CSR                    0x1001F

#define CLOCK_FORCE_HT                  0x02
#define CLOCK_ALP_AVAILABLE_REQUEST     0x08
#define CLOCK_HT_AVAILABLE_REQUEST      0x10
#define CLOCK_ALP_AVAILABLE             0x40
#define CLOCK_HT_AVAILABLE              0x80
#define WAKEUP_HT_WAIT                  0x02
#define SLEEP_KEEP_SDIO_ON              0x01

#define SDIO_HOST_INT_MASK              0x024
#define SDIO_TO_SB_MAILBOX_DATA         0x048
#define HOST_INT_MAILBOX_MASK           0x000000F0u
#define HOST_INT_CHIP_ACTIVE            0x20000000u
#define SDPCM_PROTOCOL_VERSION          (4u << 16)

#define PMU_CONTROL                     0x0600
#define PMU_CONTROL_RESOURCE_RELOAD     (2u << 13)

#define FUNCTION_FRAMES                 2
#define CLOCK_POLLS                     5000
#define FUNCTION_2_TIMEOUT_MS           5000
#define VERIFY_PIECE                    512

static uint32_t verify[VERIFY_PIECE / 4];

static int ReadClock(Chip *chip, uint8_t *value)
{
    return BackplaneReadRegister(chip->backplane, F1_CHIP_CLOCK_CSR, value);
}

static int WriteClock(Chip *chip, uint8_t value)
{
    return BackplaneWriteRegister(chip->backplane, F1_CHIP_CLOCK_CSR, value);
}

//  Requests the ALP clock alone, or the HT clock, and waits for it: for ALP either clock will do, for HT both must
//      be up (OpenBSD's CLKAV).

static int RequestClock(Chip *chip, int high_throughput)
{
    const uint8_t request = high_throughput ? CLOCK_HT_AVAILABLE_REQUEST : CLOCK_ALP_AVAILABLE_REQUEST;
    const uint8_t both = CLOCK_ALP_AVAILABLE | CLOCK_HT_AVAILABLE;
    uint8_t clock;

    if (WriteClock(chip, request) != SDHCI_OK)
    {
        return FIRMWARE_BUS_FAILED;
    }

    for (uint32_t poll = 0; poll < CLOCK_POLLS; poll++)
    {
        if (ReadClock(chip, &clock) != SDHCI_OK)
        {
            return FIRMWARE_BUS_FAILED;
        }

        if (high_throughput ? ((clock & both) == both) : ((clock & both) != 0))
        {
            return FIRMWARE_OK;
        }

        sc_Sleep(1000);
    }

    return FIRMWARE_NO_HT_CLOCK;
}

int FirmwarePrepare(Chip *chip, Sdio *sdio)
{
    const ChipCore *sdio_core = ChipFindCore(chip, CORE_SDIO_DEVICE, 0);
    uint8_t value;
    uint32_t control;

    if ((sdio_core == 0) || (ChipSetPassive(chip) != SDHCI_OK))
    {
        return FIRMWARE_BUS_FAILED;
    }

    //  From SDIO core rev 12 the core may sleep; keep it on.

    if (sdio_core->revision >= 12)
    {
        if ((BackplaneReadRegister(chip->backplane, F1_SLEEP_CSR, &value) != SDHCI_OK) ||
            (((value & SLEEP_KEEP_SDIO_ON) == 0) &&
             (BackplaneWriteRegister(chip->backplane, F1_SLEEP_CSR, value | SLEEP_KEEP_SDIO_ON) != SDHCI_OK)))
        {
            return FIRMWARE_BUS_FAILED;
        }
    }

    if ((sdio->Read8(0, CCCR_CARD_CONTROL, &value) != SDHCI_OK) ||
        (sdio->Write8(0, CCCR_CARD_CONTROL, value | CARD_CONTROL_WLAN_RESET) != SDHCI_OK) ||
        (BackplaneRead32(chip->backplane, chip->pmu->base + PMU_CONTROL, &control) != SDHCI_OK) ||
        (BackplaneWrite32(chip->backplane, chip->pmu->base + PMU_CONTROL, control | PMU_CONTROL_RESOURCE_RELOAD) != SDHCI_OK) ||
        (sdio->DisableFunction(FUNCTION_FRAMES) != SDHCI_OK) || (WriteClock(chip, 0) != SDHCI_OK))
    {
        return FIRMWARE_BUS_FAILED;
    }

    return FIRMWARE_OK;
}

static int Verify(Chip *chip, uint32_t address, const uint32_t *data, uint32_t length, uint32_t *mismatch)
{
    for (uint32_t done = 0; done < length; done += VERIFY_PIECE)
    {
        const uint32_t piece = (length - done < VERIFY_PIECE) ? length - done : VERIFY_PIECE;

        if (BackplaneReadMemory(chip->backplane, address + done, verify, piece) != SDHCI_OK)
        {
            return FIRMWARE_BUS_FAILED;
        }

        for (uint32_t word = 0; word < piece / 4; word++)
        {
            if (verify[word] != data[(done / 4) + word])
            {
                *mismatch = done + word * 4;
                return FIRMWARE_VERIFY_FAILED;
            }
        }
    }

    return FIRMWARE_OK;
}

int FirmwareWrite(Chip *chip, uint32_t offset, const uint32_t *data, uint32_t length, uint32_t reserved, uint32_t *mismatch)
{
    if ((length % 4) != 0)
    {
        return FIRMWARE_BUS_FAILED;
    }

    if ((reserved > chip->ram_size) || (offset > chip->ram_size - reserved) || (length > chip->ram_size - reserved - offset))
    {
        return FIRMWARE_TOO_LARGE;
    }

    //  The backplane needs only ALP to reach RAM.

    if ((offset == 0) && (RequestClock(chip, 0) != FIRMWARE_OK))
    {
        return FIRMWARE_BUS_FAILED;
    }

    if (BackplaneWriteMemory(chip->backplane, chip->ram_base + offset, data, length) != SDHCI_OK)
    {
        return FIRMWARE_BUS_FAILED;
    }

    const int verified = Verify(chip, chip->ram_base + offset, data, length, mismatch);

    if (verified == FIRMWARE_VERIFY_FAILED)
    {
        *mismatch += offset;
    }

    return verified;
}

int FirmwareBoot(Chip *chip, Sdio *sdio, const uint8_t *nvram, uint32_t nvram_length, uint32_t reset_vector, int *save_restore)
{
    const ChipCore *sdio_core = ChipFindCore(chip, CORE_SDIO_DEVICE, 0);
    const uint32_t nvram_address = chip->ram_base + chip->ram_size - nvram_length;
    uint32_t mismatch = 0;
    uint8_t clock;
    uint8_t wakeup;

    if ((sdio_core == 0) || ((nvram_length % 4) != 0) || (nvram_length > chip->ram_size))
    {
        return FIRMWARE_TOO_LARGE;
    }

    if ((BackplaneWriteMemory(chip->backplane, nvram_address, (const uint32_t *)nvram, nvram_length) != SDHCI_OK))
    {
        return FIRMWARE_BUS_FAILED;
    }

    const int verified = Verify(chip, nvram_address, (const uint32_t *)nvram, nvram_length, &mismatch);

    if (verified != FIRMWARE_OK)
    {
        return verified;
    }

    if ((ChipSetActive(chip, reset_vector) != SDHCI_OK) || (WriteClock(chip, 0) != SDHCI_OK))
    {
        return FIRMWARE_BUS_FAILED;
    }

    //  The firmware brings up the HT clock once it runs.

    const int clocked = RequestClock(chip, 1);

    if (clocked != FIRMWARE_OK)
    {
        return clocked;
    }

    if ((ReadClock(chip, &clock) != SDHCI_OK) || (WriteClock(chip, clock | CLOCK_FORCE_HT) != SDHCI_OK) ||
        (BackplaneWrite32(chip->backplane, sdio_core->base + SDIO_TO_SB_MAILBOX_DATA, SDPCM_PROTOCOL_VERSION) != SDHCI_OK))
    {
        return FIRMWARE_BUS_FAILED;
    }

    if (sdio->EnableFunction(FUNCTION_FRAMES, FUNCTION_2_TIMEOUT_MS) != SDHCI_OK)
    {
        return FIRMWARE_NO_FUNCTION_2;
    }

    if ((BackplaneWrite32(chip->backplane, sdio_core->base + SDIO_HOST_INT_MASK, HOST_INT_MAILBOX_MASK | HOST_INT_CHIP_ACTIVE) != SDHCI_OK) ||
        (BackplaneWriteRegister(chip->backplane, F1_WATERMARK, 8) != SDHCI_OK) || (ChipSaveRestoreCapable(chip, save_restore) != SDHCI_OK))
    {
        return FIRMWARE_BUS_FAILED;
    }

    if (*save_restore)
    {
        if ((BackplaneReadRegister(chip->backplane, F1_WAKEUP_CONTROL, &wakeup) != SDHCI_OK) ||
            (BackplaneWriteRegister(chip->backplane, F1_WAKEUP_CONTROL, wakeup | WAKEUP_HT_WAIT) != SDHCI_OK) ||
            (sdio->Write8(0, CCCR_CARD_CAPABILITY, CARD_CAPABILITY_CMD14) != SDHCI_OK) || (WriteClock(chip, CLOCK_FORCE_HT) != SDHCI_OK))
        {
            return FIRMWARE_BUS_FAILED;
        }
    }
    else if (WriteClock(chip, clock) != SDHCI_OK)
    {
        return FIRMWARE_BUS_FAILED;
    }

    return FIRMWARE_OK;
}
