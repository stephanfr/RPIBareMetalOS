// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/user_device_registry.h"

#include <string.h>

#include "uapi/usb.h"
#include "uapi/user_devices.h"

namespace
{
    constexpr uint64_t PAGE_4K = 0x1000;

    struct BoardDevice
    {
        RPIBoardType board;
        UserDeviceDescriptor descriptor;
    };

    //  Every page of registers here must also be on the board's stage-2 allow-list (hypervisor_memory.c).

    constexpr BoardDevice DEVICES[] = {
#ifdef WITH_TESTS
        {RPIBoardType::RPI3, {UserDeviceId::TEST_TIMER, DEVICE_NAME_TEST_TIMER, 0x3F003000, PAGE_4K, Interrupts::SYSTEM_TIMER_3}},
        {RPIBoardType::RPI4, {UserDeviceId::TEST_TIMER, DEVICE_NAME_TEST_TIMER, 0xFE003000, PAGE_4K, Interrupts::SYSTEM_TIMER_3}},
        {RPIBoardType::RPI5, {UserDeviceId::TEST_TIMER, DEVICE_NAME_TEST_TIMER, 0x107C003000, PAGE_4K, Interrupts::SYSTEM_TIMER_3}},
#endif

        {RPIBoardType::RPI3, {UserDeviceId::HW_RNG, DEVICE_NAME_BCM2835_RNG, 0x3F104000, PAGE_4K, Interrupts::NO_SUCH_INTERRUPT}},
        {RPIBoardType::RPI4, {UserDeviceId::HW_RNG, DEVICE_NAME_IPROC_RNG200, 0xFE104000, PAGE_4K, Interrupts::NO_SUCH_INTERRUPT}},
        {RPIBoardType::RPI5, {UserDeviceId::HW_RNG, DEVICE_NAME_IPROC_RNG200, 0x107D208000, PAGE_4K, Interrupts::NO_SUCH_INTERRUPT}},

        {RPIBoardType::RPI3, {UserDeviceId::CONSOLE_UART, DEVICE_NAME_CONSOLE_UART, 0x3F201000, PAGE_4K, Interrupts::UART0}},
        {RPIBoardType::RPI4, {UserDeviceId::CONSOLE_UART, DEVICE_NAME_CONSOLE_UART, 0xFE201000, PAGE_4K, Interrupts::UART0}},
        {RPIBoardType::RPI5, {UserDeviceId::CONSOLE_UART, DEVICE_NAME_CONSOLE_UART, 0x1F00030000, PAGE_4K, Interrupts::UART0}},

        //  The Pi 4's is EMMC2 on hardware; the kernel substitutes the legacy controller at 0xFE300000 under QEMU.

        {RPIBoardType::RPI3, {UserDeviceId::SD_CARD, DEVICE_NAME_SD_CARD, 0x3F202000, PAGE_4K, Interrupts::NO_SUCH_INTERRUPT}},
        {RPIBoardType::RPI4, {UserDeviceId::SD_CARD, DEVICE_NAME_SD_CARD, 0xFE340000, PAGE_4K, Interrupts::NO_SUCH_INTERRUPT}},
        {RPIBoardType::RPI5, {UserDeviceId::SD_CARD, DEVICE_NAME_SD_CARD, 0x1000FFF000, PAGE_4K, Interrupts::NO_SUCH_INTERRUPT}},

        //  The WiFi chip's SDIO controller: the Pi 3's Arasan, the Pi 4's legacy EMMC, the Pi 5's sdio2.  The card
        //      interrupt arrives on it.

        {RPIBoardType::RPI3, {UserDeviceId::WIFI_SDIO, DEVICE_NAME_WIFI_SDIO, 0x3F300000, PAGE_4K, Interrupts::WIFI_SDIO}},
        {RPIBoardType::RPI4, {UserDeviceId::WIFI_SDIO, DEVICE_NAME_WIFI_SDIO, 0xFE300000, PAGE_4K, Interrupts::WIFI_SDIO}},
        {RPIBoardType::RPI5, {UserDeviceId::WIFI_SDIO, DEVICE_NAME_WIFI_SDIO, 0x1001100000, PAGE_4K, Interrupts::WIFI_SDIO}},

        //  The Pi 3's DWC2 USB host controller.  The Pi 4 and Pi 5 have none: their USB hosts are out of scope.

        {RPIBoardType::RPI3, {UserDeviceId::USB, DEVICE_NAME_USB, 0x3F980000, PAGE_4K, Interrupts::USB, USB_DMA_SIZE}},

        //  The firmware says at boot where it is: InitializeUserDevices() fills that in.  EL2 leaves it mapped, not by its allow-list
        //      but as the one part of the VideoCore's memory that the kernel named to it.

        {RPIBoardType::RPI3, {UserDeviceId::FRAMEBUFFER, DEVICE_NAME_FRAMEBUFFER, 0, 0, Interrupts::NO_SUCH_INTERRUPT}},
        {RPIBoardType::RPI4, {UserDeviceId::FRAMEBUFFER, DEVICE_NAME_FRAMEBUFFER, 0, 0, Interrupts::NO_SUCH_INTERRUPT}},
        {RPIBoardType::RPI5, {UserDeviceId::FRAMEBUFFER, DEVICE_NAME_FRAMEBUFFER, 0, 0, Interrupts::NO_SUCH_INTERRUPT}},
    };
}

bool FindUserDevice(RPIBoardType board, const char *name, UserDeviceDescriptor &descriptor)
{
    for (const BoardDevice &device : DEVICES)
    {
        if ((device.board == board) && (strncmp(device.descriptor.name, name, DEVICE_NAME_LENGTH) == 0))
        {
            descriptor = device.descriptor;
            return true;
        }
    }

    return false;
}

bool FindUserDevice(RPIBoardType board, UserDeviceId id, UserDeviceDescriptor &descriptor)
{
    for (const BoardDevice &device : DEVICES)
    {
        if ((device.board == board) && (device.descriptor.id == id))
        {
            descriptor = device.descriptor;
            return true;
        }
    }

    return false;
}

minstd::optional<UserDeviceId> FindUserDeviceId(minstd::string_view name)
{
    for (const BoardDevice &device : DEVICES)
    {
        if (minstd::string_view(device.descriptor.name) == name)
        {
            return device.descriptor.id;
        }
    }

    return minstd::nullopt;
}

minstd::string_view UserDeviceName(RPIBoardType board, UserDeviceId id)
{
    UserDeviceDescriptor descriptor;

    if (FindUserDevice(board, id, descriptor))
    {
        return minstd::string_view(descriptor.name);
    }

    for (const BoardDevice &device : DEVICES)
    {
        if (device.descriptor.id == id)
        {
            return minstd::string_view(device.descriptor.name);
        }
    }

    return {};
}
