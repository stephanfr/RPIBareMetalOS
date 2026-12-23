// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "platform/rpi3/rpi3_platform_info.h"
#include "platform/address_space_layout.h"

RPI3PlatformInfo::RPI3PlatformInfo()
{
    GetPlatformDetails(GetMailboxRegisterBase());
}

RPIBoardType RPI3PlatformInfo::GetBoardType() const
{
    return RPIBoardType::RPI3;
}

const char *RPI3PlatformInfo::GetBoardTypeName() const
{
    return "Raspberry Pi 3B";
}

SchedulerClockSource RPI3PlatformInfo::GetSchedulerClockSource() const
{
    //  BCM2837 routes the system timer's compare interrupts through the ARM control block,
    //      on hardware and under QEMU's raspi3b alike.

    return SchedulerClockSource::BCM_SYSTEM_TIMER_COMPARE_1;
}

EMMCControllerType RPI3PlatformInfo::GetEMMCControllerType() const
{
    return EMMCControllerType::BCM2835_SDHOST;
}

uint8_t *RPI3PlatformInfo::GetARMLocalBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)ARM_LOCAL_BASE);
}

uint8_t *RPI3PlatformInfo::GetMMIOBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)BCM2837_IO_BASE);
}

uint8_t *RPI3PlatformInfo::GetMailboxRegisterBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)BCM2837_MAILBOX_REGISTER_BASE);
}

uint8_t *RPI3PlatformInfo::GetEMMCBase() const
{
    return (uint8_t *)PhysicalToKernelVirtualAddress((uint64_t)BCM2837_SDHOST_BASE);
}

uint32_t RPI3PlatformInfo::GetGPUClockRate() const
{
    return BCM2837_SYSTEM_CLOCK;
}

uint32_t RPI3PlatformInfo::GetNumberOfCores() const
{
    return 4;
}

//  A Pi 3 or Zero 2 W has 512 MB to 1 GB: 64 KB each way carries 26 Mbit/s over a 20 ms round trip, at 128 KB a
//      connection.

minimaltcpip::tcp_buffer_sizes RPI3PlatformInfo::GetTcpBufferSizes() const
{
    return {.send_ = 64 * 1024, .receive_ = 64 * 1024};
}
