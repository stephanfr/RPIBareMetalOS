// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "backplane.h"

//  The function 1 register addresses and clock bits are Broadcom's, as OpenBSD's if_bwfm_sdio.h names them.

#define FUNCTION_BACKPLANE              1

#define WINDOW_ADDRESS_LOW              0x1000A
#define WINDOW_ADDRESS_MID              0x1000B
#define WINDOW_ADDRESS_HIGH             0x1000C
#define CHIP_CLOCK_CSR                  0x1000E
#define SDIO_PULL_UP                    0x1000F

#define WINDOW_OFFSET_MASK              0x7FFF
#define WINDOW_ACCESS_32                0x8000

#define CLOCK_FORCE_ALP                 0x01
#define CLOCK_ALP_AVAILABLE_REQUEST     0x08
#define CLOCK_FORCE_HW_REQUEST_OFF      0x20
#define CLOCK_ALP_AVAILABLE             0x40
#define CLOCK_HT_AVAILABLE              0x80

#define ALP_ATTEMPTS                    100
#define ALP_POLL_MS                     1

void BackplaneInitialize(Backplane *backplane, Sdio *sdio)
{
    backplane->sdio = sdio;
    backplane->window = 0;
    backplane->window_set = 0;
}

int BackplaneReadRegister(Backplane *backplane, uint32_t address, uint8_t *value)
{
    return backplane->sdio->Read8(FUNCTION_BACKPLANE, address, value);
}

int BackplaneWriteRegister(Backplane *backplane, uint32_t address, uint8_t value)
{
    return backplane->sdio->Write8(FUNCTION_BACKPLANE, address, value);
}

int BackplaneSelectWindow(Backplane *backplane, uint32_t address)
{
    const uint32_t window = address & ~WINDOW_OFFSET_MASK;

    if (backplane->window_set && (backplane->window == window))
    {
        return SDHCI_OK;
    }

    backplane->window_set = 0;

    if ((BackplaneWriteRegister(backplane, WINDOW_ADDRESS_LOW, (uint8_t)((window >> 8) & 0x80)) != SDHCI_OK) ||
        (BackplaneWriteRegister(backplane, WINDOW_ADDRESS_MID, (uint8_t)(window >> 16)) != SDHCI_OK) ||
        (BackplaneWriteRegister(backplane, WINDOW_ADDRESS_HIGH, (uint8_t)(window >> 24)) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    backplane->window = window;
    backplane->window_set = 1;

    return SDHCI_OK;
}

int BackplaneRead32(Backplane *backplane, uint32_t address, uint32_t *value)
{
    if (BackplaneSelectWindow(backplane, address) != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    return backplane->sdio->ReadBytes(FUNCTION_BACKPLANE, (address & WINDOW_OFFSET_MASK) | WINDOW_ACCESS_32, value, 4);
}

int BackplaneWrite32(Backplane *backplane, uint32_t address, uint32_t value)
{
    if (BackplaneSelectWindow(backplane, address) != SDHCI_OK)
    {
        return SDHCI_FAILED;
    }

    return backplane->sdio->WriteBytes(FUNCTION_BACKPLANE, (address & WINDOW_OFFSET_MASK) | WINDOW_ACCESS_32, &value, 4);
}

static int Memory(Backplane *backplane, int write, uint32_t address, uint32_t *buffer, uint32_t length)
{
    if ((length % 4) != 0)
    {
        return SDHCI_FAILED;
    }

    while (length > 0)
    {
        const uint32_t offset = address & WINDOW_OFFSET_MASK;
        const uint32_t room = WINDOW_OFFSET_MASK + 1 - offset;
        const uint32_t piece = (length < room) ? length : room;

        if (BackplaneSelectWindow(backplane, address) != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        const int result = write ? backplane->sdio->Write(FUNCTION_BACKPLANE, offset | WINDOW_ACCESS_32, true, buffer, piece)
                                 : backplane->sdio->Read(FUNCTION_BACKPLANE, offset | WINDOW_ACCESS_32, true, buffer, piece);

        if (result != SDHCI_OK)
        {
            return SDHCI_FAILED;
        }

        address += piece;
        buffer += piece / 4;
        length -= piece;
    }

    return SDHCI_OK;
}

int BackplaneReadMemory(Backplane *backplane, uint32_t address, uint32_t *buffer, uint32_t length)
{
    return Memory(backplane, 0, address, buffer, length);
}

int BackplaneWriteMemory(Backplane *backplane, uint32_t address, const uint32_t *buffer, uint32_t length)
{
    return Memory(backplane, 1, address, (uint32_t *)buffer, length);
}

int BackplaneRequestAlp(Backplane *backplane)
{
    const uint8_t request = CLOCK_ALP_AVAILABLE_REQUEST | CLOCK_FORCE_HW_REQUEST_OFF;
    const uint8_t available = CLOCK_ALP_AVAILABLE | CLOCK_HT_AVAILABLE;
    uint8_t clock;

    if ((BackplaneWriteRegister(backplane, CHIP_CLOCK_CSR, request) != SDHCI_OK) ||
        (BackplaneReadRegister(backplane, CHIP_CLOCK_CSR, &clock) != SDHCI_OK) || ((clock & (uint8_t)~available) != request))
    {
        return SDHCI_FAILED;
    }

    for (uint32_t attempt = 0; (clock & available) == 0; attempt++)
    {
        if ((attempt >= ALP_ATTEMPTS) || (BackplaneReadRegister(backplane, CHIP_CLOCK_CSR, &clock) != SDHCI_OK))
        {
            return SDHCI_FAILED;
        }

        SdhciHost::SleepMs(ALP_POLL_MS);
    }

    if ((BackplaneWriteRegister(backplane, CHIP_CLOCK_CSR, CLOCK_FORCE_HW_REQUEST_OFF | CLOCK_FORCE_ALP) != SDHCI_OK) ||
        (BackplaneWriteRegister(backplane, SDIO_PULL_UP, 0) != SDHCI_OK))
    {
        return SDHCI_FAILED;
    }

    return SDHCI_OK;
}

int BackplaneReader32(void *context, uint32_t address, uint32_t *value)
{
    return BackplaneRead32((Backplane *)context, address, value);
}
