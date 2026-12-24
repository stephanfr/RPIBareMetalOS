// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "os_config.h"

#include "platform/platform_info.h"

class RPI3PlatformInfo final : public PlatformInfo
{
public:
    RPI3PlatformInfo();

    RPIBoardType GetBoardType() const override;
    SchedulerClockSource GetSchedulerClockSource() const override;
    EMMCControllerType GetEMMCControllerType() const override;
    
    const char *GetBoardTypeName() const override;
    uint8_t *GetARMLocalBase() const override;
    uint8_t *GetMMIOBase() const override;
    uint8_t *GetMailboxRegisterBase() const override;
    uint8_t *GetEMMCBase() const override;
    uint32_t GetGPUClockRate() const override;
    uint32_t GetNumberOfCores() const override;
    minimaltcpip::tcp_buffer_sizes GetTcpBufferSizes() const override;

private:
    const uint8_t *ARM_LOCAL_BASE = reinterpret_cast<const uint8_t *>(0x40000000);
    const uint8_t *BCM2837_IO_BASE = reinterpret_cast<const uint8_t *>(0x3F000000);
    const uint8_t *BCM2837_MAILBOX_REGISTER_BASE = reinterpret_cast<const uint8_t *>(BCM2837_IO_BASE + 0x0000B880);
    const uint8_t *BCM2837_EMMC_BASE = reinterpret_cast<const uint8_t *>(BCM2837_IO_BASE + 0x00300000);
    const uint8_t *BCM2837_SDHOST_BASE = reinterpret_cast<const uint8_t *>(BCM2837_IO_BASE + 0x00202000);
    const uint32_t BCM2837_SYSTEM_CLOCK = FREQUENCY_400MHZ;
};
