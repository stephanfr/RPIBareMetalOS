// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "os_stdinclude.h"

#include <array>
#include <fixed_string>

#include <minimaltcpip.h>

#include "cpu_part_nums.h"
#include "kernel_command_line.h"
#include "platform/board_type.h"

typedef enum class SchedulerClockSource : uint32_t
{
    BCM_SYSTEM_TIMER_COMPARE_1 = 0,
    ARM_GENERIC_TIMER
} SchedulerClockSource;

typedef enum class EMMCControllerType : uint32_t
{
    BCM2837_ARASAN = 0,
    BCM2711_EMMC2,
    BCM2712_SDHCI,
    BCM2835_SDHOST
} EMMCControllerType;


class PlatformInfo
{
public:
    PlatformInfo()
        : host_(KernelCommandLine::Host())
    {
    }


    HostType GetHostType() const
    {
        return host_;
    }


    virtual RPIBoardType GetBoardType() const = 0;
    virtual SchedulerClockSource GetSchedulerClockSource() const = 0;
    virtual EMMCControllerType GetEMMCControllerType() const = 0;

    virtual const char *GetBoardTypeName() const = 0;
    virtual uint8_t *GetARMLocalBase() const = 0;
    virtual uint8_t *GetMMIOBase() const = 0;
    virtual uint8_t *GetMailboxRegisterBase() const = 0;
    virtual uint8_t *GetEMMCBase() const = 0;
    virtual uint32_t GetGPUClockRate() const = 0;
    virtual uint32_t GetNumberOfCores() const = 0;

    //  The size of each TCP connection's buffers: a connection moves at most one window each round trip.
    virtual minimaltcpip::tcp_buffer_sizes GetTcpBufferSizes() const = 0;

    bool IsRPI3() const
    {
        return GetBoardType() == RPIBoardType::RPI3;
    }

    bool IsRPI4() const
    {
        return GetBoardType() == RPIBoardType::RPI4;
    }

    bool IsRPI5() const
    {
        return GetBoardType() == RPIBoardType::RPI5;
    }

    //  The Pi 3B+ is the only Pi 3 with the WiFi chip (board_revision.h).

    bool IsRPI3BPlus() const;
    
    bool PlatformDetailsValid() const
    {
        return platform_details_valid_;
    }

    uint32_t GetBoardModelNumber() const
    {
        return board_model_number_;
    }

    uint32_t GetBoardRevision() const
    {
        return board_revision_;
    }

    uint64_t GetBoardSerialNumber() const
    {
        return board_serial_number_;
    }

    const minimaltcpip::mac_address &GetBoardMACAddress() const
    {
        return board_mac_address_;
    }

    uint32_t GetMemoryBaseAddress() const
    {
        return memory_base_address_;
    }

    uint64_t GetMemorySizeInBytes() const
    {
        return memory_size_in_bytes_;
    }

    void DecodeBoardRevision(minstd::string &buffer) const;

protected:

    bool GetPlatformDetails(uint8_t *mailbox_register_base);

private:
    
    HostType host_;

    uint32_t board_model_number_;
    uint32_t board_revision_;
    uint64_t board_serial_number_;
    minimaltcpip::mac_address board_mac_address_;

    //  Populated from GET_ARM_MEMORY when the mailbox answers it. On every
    //      real Raspberry Pi to date this is 0 -- RAM always starts at
    //      physical address 0 -- so a 0 here on a board whose mailbox tag
    //      goes unanswered (e.g. RPi5) is the architecturally correct value,
    //      not a missing one.
    
    uint32_t memory_base_address_;
    uint64_t memory_size_in_bytes_;
    bool platform_details_valid_ = false;
};

const PlatformInfo &GetPlatformInfo();
