// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The BCM2835's SDHOST controller as an SdHost: the Pi 3's card runs on it once its pins are set to ALT0.  The page
//      is allowed at stage-2 (it is not a bus master), so its registers are plain loads and stores; the command
//      translation is sdhost_command.h.

#include "sd_host.h"

class SdhostHost : public SdHost
{
public:
    SdhostHost(uint32_t device, uint64_t registers, uint32_t host_clock_hz);

    int IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms) override;
    int IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData &data) override;

    uint32_t Response(uint32_t index) const override
    {
        return response_[index];
    }

    uint32_t ErrorFlags() const override
    {
        return error_flags_;
    }

    void ResetCommandAndDataLines() const override;

    int RecoverFromCommandTimeout() const override;

    int Reset() const override;

    int SwitchClockRate(uint32_t target_hz) const override;

    int UseHighSpeed() const override;

    uint32_t ClockHz(uint32_t target_hz) const override;

    void UseSdCardSlot() const override
    {
    }

    void UseFourDataLines() const override;
    void MaskCardInterrupt() const override;
    void ClearInterruptFlags() const override;

    char *DescribeRegisters(char *next) const override;

    void SetTransferAborter(SdhciTransferAborter *aborter) override
    {
        aborter_ = aborter;
    }

    uint32_t TransferAborts() const override
    {
        return transfer_aborts_;
    }

private:
    uint32_t Read(uint32_t offset) const;
    void Write(uint32_t offset, uint32_t value) const;

    bool WaitFor(uint32_t offset, uint32_t mask, bool set, uint32_t timeout_ms) const;

    int Issue(uint32_t command, uint32_t argument, uint32_t timeout_ms, const SdhciData *data);
    int TransferData(const SdhciData &data, uint32_t command);
    void AbortDataTransfer(uint32_t command);
    bool FinishTransfer(bool write) const;
    void ForceDataMode() const;
    void DrainFifo() const;
    void LogFailure(uint32_t command, uint32_t words_left);

    uint64_t registers_;
    uint32_t device_; //  sc_DeviceOpen's handle
    uint32_t host_clock_hz_;

    uint32_t response_[4] = {};
    uint32_t error_flags_ = 0;
    uint32_t transfer_aborts_ = 0;
    uint32_t failures_logged_ = 0;
    SdhciTransferAborter *aborter_ = nullptr;
};