// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "platform/rpi5/rpi5_platform_info.h"
#include "platform/address_space_layout.h"

RPI5PlatformInfo::RPI5PlatformInfo()
{
    GetPlatformDetails(GetMailboxRegisterBase());
}

RPIBoardType RPI5PlatformInfo::GetBoardType() const
{
    return RPIBoardType::RPI5;
}

const char *RPI5PlatformInfo::GetBoardTypeName() const
{
    return "Raspberry Pi 5";
}
SchedulerClockSource RPI5PlatformInfo::GetSchedulerClockSource() const
{
    return SchedulerClockSource::ARM_GENERIC_TIMER;
}

EMMCControllerType RPI5PlatformInfo::GetEMMCControllerType() const
{
    return EMMCControllerType::BCM2712_SDHCI;
}

uint8_t *RPI5PlatformInfo::GetARMLocalBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)BCM2712_ARM_LOCAL_BASE);
}

uint8_t *RPI5PlatformInfo::GetMMIOBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)BCM2712_IO_BASE);
}

uint8_t *RPI5PlatformInfo::GetMailboxRegisterBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)BCM2712_MAILBOX_REGISTER_BASE);
}

uint8_t *RPI5PlatformInfo::GetEMMCBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)BCM2712_EMMC_BASE);
}

uint32_t RPI5PlatformInfo::GetGPUClockRate() const
{
    return BCM2712_SYSTEM_CLOCK;
}

uint32_t RPI5PlatformInfo::GetNumberOfCores() const
{
    return 4;
}

//  256 KB each way carries 21 Mbit/s over a 100 ms round trip, at 512 KB a connection.

minimaltcpip::tcp_buffer_sizes RPI5PlatformInfo::GetTcpBufferSizes() const
{
    return {.send_ = 256 * 1024, .receive_ = 256 * 1024};
}
