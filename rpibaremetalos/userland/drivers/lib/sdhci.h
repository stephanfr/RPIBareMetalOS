// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  An SDHCI host controller driven by PIO, as the Pi's controllers lay out their registers: shared by the SD card and
//      WiFi drivers.  EL2 traps every register access and refuses DMA, so each 32-bit access costs a trip to EL2; a
//      block of data takes one sc_DeviceTransfer instead, or single accesses where that isn't supported.
//
//  SdhciHost is the standard SDHCI 3.0 behaviour; a controller that differs is a subclass (sdhci_controllers.cpp),
//      and SdhciHost::Create() is the one place a controller is chosen:
//
//      SdhciHost *host = SdhciHost::Create(SD_CARD_ARGUMENT_CONTROLLER(arg), device, registers, clock_hz);
//
//  Waits poll, briefly at full speed and then sleeping between polls: a block is usually ready within the spin, and
//      the sleeps keep a slow card from holding the core.

#include <stdint.h>

#include "sd_card.h"
#include "sdhci_clock.h"

#define SDHCI_BLOCK_SIZE_COUNT          0x04
#define SDHCI_ARG1                      0x08
#define SDHCI_COMMAND                   0x0C
#define SDHCI_RESPONSE0                 0x10
#define SDHCI_RESPONSE1                 0x14
#define SDHCI_RESPONSE2                 0x18
#define SDHCI_RESPONSE3                 0x1C
#define SDHCI_DATA                      0x20
#define SDHCI_STATUS                    0x24
#define SDHCI_CONTROL0                  0x28
#define SDHCI_CONTROL1                  0x2C
#define SDHCI_INT_FLAGS                 0x30
#define SDHCI_INT_MASK                  0x34
#define SDHCI_INT_ENABLE                0x38
#define SDHCI_CONTROL2                  0x3C
#define SDHCI_SLOT_STATUS_VERSION       0xFC    /* the specification version in bits 23-16 */

#define CONTROL0_BUS_POWER_3V3          (0x0Fu << 8)
#define CONTROL0_HIGH_SPEED             (1u << 2)
#define CONTROL0_FOUR_DATA_LINES        (1u << 1)

#define CONTROL1_RESET_DATA             0x04000000u
#define CONTROL1_RESET_COMMAND          0x02000000u
#define CONTROL1_RESET_HOST             0x01000000u
#define CONTROL1_RESET_ALL              (CONTROL1_RESET_DATA | CONTROL1_RESET_COMMAND | CONTROL1_RESET_HOST)
#define CONTROL1_CLOCK_ENABLE           0x00000004u
#define CONTROL1_CLOCK_STABLE           0x00000002u
#define CONTROL1_CLOCK_INTERNAL_ENABLE  0x00000001u
#define CONTROL1_DATA_TIMEOUT_MASK      (0xFu << 16)
#define CONTROL1_DATA_TIMEOUT           (11u << 16)

#define STATUS_COMMAND_INHIBIT          0x00000001u
#define STATUS_DATA_INHIBIT             0x00000002u

#define INT_ERROR_MASK                  0xFFFF0000u
#define INT_ALL                         0xFFFFFFFFu
#define INT_COMMAND_TIMEOUT             0x00010000u
#define INT_ERROR                       0x00008000u
#define INT_CARD                        0x00000100u
#define INT_READ_READY                  0x00000020u
#define INT_WRITE_READY                 0x00000010u
#define INT_DATA_DONE                   0x00000002u
#define INT_COMMAND_DONE                0x00000001u

#define CMD_BLOCK_COUNT                 (1u << 1)
#define CMD_AUTO_CMD12                  (1u << 2)
#define CMD_READ                        (1u << 4)
#define CMD_MULTI_BLOCK                 (1u << 5)
#define CMD_RESPONSE_MASK               (3u << 16)
#define CMD_RESPONSE_136                (1u << 16)
#define CMD_RESPONSE_48                 (2u << 16)
#define CMD_RESPONSE_48_BUSY            (3u << 16)
#define CMD_CRC                         (1u << 19)
#define CMD_INDEX_CHECK                 (1u << 20)
#define CMD_DATA                        (1u << 21)
#define CMD_ABORT                       (3u << 22)
#define CMD_INDEX(index)                ((uint32_t)(index) << 24)

#define CMD_GO_IDLE                     (CMD_INDEX(0))
#define CMD_SEND_RELATIVE_ADDR          (CMD_INDEX(3) | CMD_RESPONSE_48 | CMD_CRC)
#define CMD_SELECT_CARD                 (CMD_INDEX(7) | CMD_RESPONSE_48_BUSY | CMD_CRC)

#define SDHCI_CLOCK_SETUP_HZ            400000u
#define SDHCI_CLOCK_DEFAULT_SPEED_HZ    25000000u
#define SDHCI_CLOCK_HIGH_SPEED_HZ       50000000u

//  Results.  SDHCI_ERROR_WITH_FLAGS leaves the interrupt register's error bits in ErrorFlags().

#define SDHCI_OK                        0
#define SDHCI_FAILED                    -1
#define SDHCI_ERROR_WITH_FLAGS          -2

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

class SdhciHost
{
public:
    //  The host for a SD_CARD_CONTROLLER_*, built once, or null for a controller this library doesn't know.  Reads the
    //      counter frequency, and the specification version for the divider.

    static SdhciHost *Create(uint32_t controller, uint32_t device, uint64_t registers, uint32_t host_clock_hz);

    static void SleepMs(uint32_t milliseconds);

    uint32_t Read(uint32_t offset) const;
    void Write(uint32_t offset, uint32_t value) const;

    //  True once (register & mask) is non-zero, or zero when !set; false after timeout_ms.

    bool WaitFor(uint32_t offset, uint32_t mask, bool set, uint32_t timeout_ms) const;

    bool ResetLines(uint32_t lines) const;
    void ResetCommandAndDataLines() const;

    //  A command and its response; with 'data', its data by PIO.  A data command that fails is aborted.

    int IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms);
    int IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData &data);

    //  A command timeout is what a card that doesn't know the command gives: reset the command line and carry on.

    int RecoverFromCommandTimeout() const;

    //  The software reset, bus power, the setup clock and interrupts as status only; SDHCI_OK when the clock is stable.

    int Reset() const;

    int SwitchClockRate(uint32_t target_hz) const;

    //  The host's half of high speed, once the card has switched: high-speed timing, then the clock up to 50 MHz.

    int UseHighSpeed() const;

    //  The clock SwitchClockRate() gives for 'target_hz'.

    uint32_t ClockHz(uint32_t target_hz) const;

    //  Connects the controller to the board's SD card slot, before Reset().  Most controllers already are.

    virtual void UseSdCardSlot() const
    {
    }

    void SetTransferAborter(SdhciTransferAborter *aborter)
    {
        aborter_ = aborter;
    }

    uint32_t Response(uint32_t index) const
    {
        return response_[index];
    }

    uint32_t ErrorFlags() const
    {
        return error_flags_;
    }

    uint32_t TransferAborts() const
    {
        return transfer_aborts_;
    }

    void ClearTransferAborts()
    {
        transfer_aborts_ = 0;
    }

protected:
    SdhciHost(uint32_t device, uint64_t registers, uint32_t host_clock_hz);
    ~SdhciHost() = default;

    uint64_t Registers() const
    {
        return registers_;
    }

    virtual void SoftwareReset() const;
    virtual void ApplyBusPower() const;

private:
    uint64_t registers_;
    uint32_t device_; //  sc_DeviceOpen's handle
    SdhciClock clock_;
    uint64_t ticks_per_us_;

    uint32_t response_[4] = {};
    uint32_t error_flags_ = 0;
    uint32_t transfer_aborts_ = 0;
    bool single_accesses_ = false; //  set once sc_DeviceTransfer answers DEVICE_NOT_SUPPORTED
    SdhciTransferAborter *aborter_ = nullptr;

    int Issue(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData *data);
    bool WaitForValue(uint32_t offset, uint32_t mask, bool set, uint32_t timeout_ms, uint32_t &value) const;
    int TransferData(const SdhciData &data, uint32_t command);
    int TransferBlock(uint32_t *data, uint32_t words, bool write);
    void TransferBlockBySingleAccesses(uint32_t *data, uint32_t words, bool write) const;
    void AbortDataTransfer(uint32_t command);
    int SetupClock() const;
};
