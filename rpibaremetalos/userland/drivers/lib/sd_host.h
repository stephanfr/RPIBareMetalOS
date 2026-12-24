// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The host interface the SD card driver uses, whatever controller drives the card: SDHCI (sdhci.h) on the Pi 3's
//      Arasan, the Pi 4's EMMC2 and the Pi 5's BCM2712, and SDHOST (sdhost_host.h) on the Pi 3's SDHOST.  Command
//      encoding is the SDHCI one (sdhci.h's CMD_* macros); a controller that lays its registers out differently
//      translates it.
//
//  SdHost::Create() is the one place a controller is chosen:
//
//      SdHost *host = SdHost::Create(SD_CARD_ARGUMENT_CONTROLLER(arg), device, registers, clock_hz);

#include <stdint.h>

#include "sd_card.h"

//  A data command's transfer: 'blocks' of 'block_size' bytes, a multiple of 4, at 'buffer'.

struct SdhciData
{
    uint32_t *buffer;
    uint32_t block_size;
    uint32_t blocks;
};

//  Stops a data command that failed part way, after the host has reset its lines.

class SdhciTransferAborter
{
public:
    virtual void AbortTransfer(uint32_t command) = 0;

protected:
    ~SdhciTransferAborter() = default;
};

class SdHost
{
public:
    //  No virtual destructor: the hosts are built once and live for the driver's life, and a virtual destructor
    //      would pull in atexit, which EL0 has no.

    //  The host for a SD_CARD_CONTROLLER_*, built once, or null for a controller this library doesn't know.

    static SdHost *Create(uint32_t controller, uint32_t device, uint64_t registers, uint32_t host_clock_hz);

    //  Sleeps 'milliseconds'; the hosts' waits are built on it.

    static void SleepMs(uint32_t milliseconds);

    //  A command and its response; with 'data', its data by PIO.  A data command that fails is aborted.

    virtual int IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms) = 0;
    virtual int IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData &data) = 0;

    virtual uint32_t Response(uint32_t index) const = 0;
    virtual uint32_t ErrorFlags() const = 0;

    virtual void ResetCommandAndDataLines() const = 0;

    //  A command timeout is what a card that doesn't know the command gives: reset the command line and carry on.

    virtual int RecoverFromCommandTimeout() const = 0;

    //  The software reset, bus power, the setup clock and interrupts as status only; SDHCI_OK when the clock is stable.

    virtual int Reset() const = 0;

    virtual int SwitchClockRate(uint32_t target_hz) const = 0;

    //  The host's half of high speed, once the card has switched: high-speed timing, then the clock up to 50 MHz.

    virtual int UseHighSpeed() const = 0;

    //  The clock SwitchClockRate() gives for 'target_hz'.

    virtual uint32_t ClockHz(uint32_t target_hz) const = 0;

    //  Connects the controller to the board's SD card slot, before Reset().  Most controllers already are.

    virtual void UseSdCardSlot() const = 0;

    //  The four data lines, and the card interrupt masked until the driver needs it.

    virtual void UseFourDataLines() const = 0;
    virtual void MaskCardInterrupt() const = 0;

    //  Every interrupt flag cleared, once the card is up.

    virtual void ClearInterruptFlags() const = 0;

    //  Appends the register a refused high-speed switch is described with, named, at 'next'; returns the new end.

    virtual char *DescribeRegisters(char *next) const = 0;

    virtual void SetTransferAborter(SdhciTransferAborter *aborter) = 0;
    virtual uint32_t TransferAborts() const = 0;
    virtual void ClearTransferAborts() = 0;
};