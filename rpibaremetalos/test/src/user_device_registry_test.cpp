// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "devices/user_device_registry.h"

#include <string.h>

#include "platform/address_space_layout.h"
#include "uapi/user_devices.h"

namespace
{
    constexpr RPIBoardType BOARDS[] = {RPIBoardType::RPI3, RPIBoardType::RPI4, RPIBoardType::RPI5};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UserDeviceRegistryTests)
    {};
#pragma GCC diagnostic pop

    TEST(UserDeviceRegistryTests, TheTestTimerIsSystemTimerChannelThreeOnEveryBoard)
    {
        constexpr uint64_t SYSTEM_TIMERS[] = {0x3F003000, 0xFE003000, 0x107C003000};

        for (uint32_t i = 0; i < 3; i++)
        {
            UserDeviceDescriptor descriptor{};

            CHECK_TRUE(FindUserDevice(BOARDS[i], DEVICE_NAME_TEST_TIMER, descriptor));
            CHECK_EQUAL(static_cast<int>(UserDeviceId::TEST_TIMER), static_cast<int>(descriptor.id));
            CHECK_EQUAL(SYSTEM_TIMERS[i], descriptor.registers_physical);
            CHECK_EQUAL(0x1000ULL, descriptor.registers_size);
            CHECK_EQUAL(static_cast<int>(Interrupts::SYSTEM_TIMER_3), static_cast<int>(descriptor.interrupt));
        }
    }

    TEST(UserDeviceRegistryTests, TheHardwareRNGIsNamedForItsRegisterLayout)
    {
        constexpr const char *NAMES[] = {DEVICE_NAME_BCM2835_RNG, DEVICE_NAME_IPROC_RNG200, DEVICE_NAME_IPROC_RNG200};
        constexpr const char *OTHER_NAMES[] = {DEVICE_NAME_IPROC_RNG200, DEVICE_NAME_BCM2835_RNG, DEVICE_NAME_BCM2835_RNG};
        constexpr uint64_t RNGS[] = {0x3F104000, 0xFE104000, 0x107D208000};

        for (uint32_t i = 0; i < 3; i++)
        {
            UserDeviceDescriptor descriptor{};

            CHECK_TRUE(FindUserDevice(BOARDS[i], NAMES[i], descriptor));
            CHECK_EQUAL(static_cast<int>(UserDeviceId::HW_RNG), static_cast<int>(descriptor.id));
            CHECK_EQUAL(RNGS[i], descriptor.registers_physical);
            CHECK_EQUAL(0x1000ULL, descriptor.registers_size);
            CHECK_EQUAL(static_cast<int>(Interrupts::NO_SUCH_INTERRUPT), static_cast<int>(descriptor.interrupt));

            CHECK_FALSE(FindUserDevice(BOARDS[i], OTHER_NAMES[i], descriptor));
        }
    }

    TEST(UserDeviceRegistryTests, EveryBoardHasItsSDControllerWithoutAnInterrupt)
    {
        constexpr uint64_t CONTROLLERS[] = {0x3F202000, 0xFE340000, 0x1000FFF000};

        for (uint32_t i = 0; i < 3; i++)
        {
            UserDeviceDescriptor descriptor{};

            CHECK_TRUE(FindUserDevice(BOARDS[i], DEVICE_NAME_SD_CARD, descriptor));
            CHECK_EQUAL(static_cast<int>(UserDeviceId::SD_CARD), static_cast<int>(descriptor.id));
            CHECK_EQUAL(CONTROLLERS[i], descriptor.registers_physical);
            CHECK_EQUAL(0x1000ULL, descriptor.registers_size);
            CHECK_EQUAL(static_cast<int>(Interrupts::NO_SUCH_INTERRUPT), static_cast<int>(descriptor.interrupt));
        }
    }

    TEST(UserDeviceRegistryTests, TheWiFiControllerTakesTheCardInterruptOnEveryBoard)
    {
        constexpr uint64_t CONTROLLERS[] = {0x3F300000, 0xFE300000, 0x1001100000};

        for (uint32_t i = 0; i < 3; i++)
        {
            UserDeviceDescriptor descriptor{};

            CHECK_TRUE(FindUserDevice(BOARDS[i], DEVICE_NAME_WIFI_SDIO, descriptor));
            CHECK_EQUAL(static_cast<int>(UserDeviceId::WIFI_SDIO), static_cast<int>(descriptor.id));
            CHECK_EQUAL(CONTROLLERS[i], descriptor.registers_physical);
            CHECK_EQUAL(0x1000ULL, descriptor.registers_size);
            CHECK_EQUAL(static_cast<int>(Interrupts::WIFI_SDIO), static_cast<int>(descriptor.interrupt));
        }
    }

    TEST(UserDeviceRegistryTests, OnlyThePi3HasAUsbController)
    {
        UserDeviceDescriptor descriptor{};

        CHECK_TRUE(FindUserDevice(RPIBoardType::RPI3, DEVICE_NAME_USB, descriptor));
        CHECK_EQUAL(static_cast<int>(UserDeviceId::USB), static_cast<int>(descriptor.id));
        CHECK_EQUAL(0x3F980000ULL, descriptor.registers_physical);
        CHECK_EQUAL(0x1000ULL, descriptor.registers_size);
        CHECK_EQUAL(static_cast<int>(Interrupts::USB), static_cast<int>(descriptor.interrupt));

        CHECK_FALSE(FindUserDevice(RPIBoardType::RPI4, DEVICE_NAME_USB, descriptor));
        CHECK_FALSE(FindUserDevice(RPIBoardType::RPI5, DEVICE_NAME_USB, descriptor));
    }

    TEST(UserDeviceRegistryTests, EveryBoardMayHaveAFramebufferWhoseAddressIsFilledInAtBoot)
    {
        for (const RPIBoardType board : BOARDS)
        {
            UserDeviceDescriptor descriptor{};

            CHECK_TRUE(FindUserDevice(board, DEVICE_NAME_FRAMEBUFFER, descriptor));
            CHECK_EQUAL(static_cast<int>(UserDeviceId::FRAMEBUFFER), static_cast<int>(descriptor.id));
            CHECK_EQUAL(0ULL, descriptor.registers_physical);
            CHECK_EQUAL(0ULL, descriptor.registers_size);
            CHECK_EQUAL(static_cast<int>(Interrupts::NO_SUCH_INTERRUPT), static_cast<int>(descriptor.interrupt));
        }
    }

    TEST(UserDeviceRegistryTests, LookupByNameAndByIdAgree)
    {
        for (RPIBoardType board : BOARDS)
        {
            UserDeviceDescriptor by_name{};
            UserDeviceDescriptor by_id{};

            CHECK_TRUE(FindUserDevice(board, DEVICE_NAME_TEST_TIMER, by_name));
            CHECK_TRUE(FindUserDevice(board, UserDeviceId::TEST_TIMER, by_id));
            CHECK_EQUAL(by_name.registers_physical, by_id.registers_physical);
            STRCMP_EQUAL(by_name.name, by_id.name);
        }
    }

    TEST(UserDeviceRegistryTests, UnknownNamesBoardsAndIdsAreNotFound)
    {
        UserDeviceDescriptor descriptor{};

        CHECK_FALSE(FindUserDevice(RPIBoardType::RPI4, "no-such-device", descriptor));
        CHECK_FALSE(FindUserDevice(RPIBoardType::RPI4, "", descriptor));
        CHECK_FALSE(FindUserDevice(RPIBoardType::RPI4, "test-time", descriptor));
        CHECK_FALSE(FindUserDevice(RPIBoardType::RPI4, "test-timers", descriptor));
        CHECK_FALSE(FindUserDevice(RPIBoardType::UNKNOWN, DEVICE_NAME_TEST_TIMER, descriptor));
        CHECK_FALSE(FindUserDevice(RPIBoardType::RPI4, UserDeviceId::COUNT, descriptor));
    }

    TEST(UserDeviceRegistryTests, EveryDeviceFitsItsWindowSlot)
    {
        for (RPIBoardType board : BOARDS)
        {
            for (uint32_t id = 0; id < static_cast<uint32_t>(UserDeviceId::COUNT); id++)
            {
                UserDeviceDescriptor descriptor{};

                if (!FindUserDevice(board, static_cast<UserDeviceId>(id), descriptor) || (descriptor.id == UserDeviceId::FRAMEBUFFER))
                {
                    continue;
                }

                CHECK_EQUAL(0ULL, descriptor.registers_physical % 0x1000);
                CHECK_EQUAL(0ULL, descriptor.registers_size % 0x1000);
                CHECK_TRUE(descriptor.registers_size != 0);
                CHECK_TRUE(descriptor.registers_size <= USER_DEVICE_SLOT);
                CHECK_TRUE(strnlen(descriptor.name, DEVICE_NAME_LENGTH) < DEVICE_NAME_LENGTH);
            }
        }

        CHECK_TRUE(USER_DEVICE_BASE + (static_cast<uint64_t>(UserDeviceId::COUNT) * USER_DEVICE_SLOT) <= USER_DEVICE_TOP);
    }

    TEST(UserDeviceRegistryTests, DmaMemoryLiesBetweenItsRegistersAndTheNextDevice)
    {
        uint32_t with_dma_memory = 0;

        for (const RPIBoardType board : BOARDS)
        {
            for (uint32_t id = 0; id < static_cast<uint32_t>(UserDeviceId::COUNT); id++)
            {
                UserDeviceDescriptor descriptor{};

                if (!FindUserDevice(board, static_cast<UserDeviceId>(id), descriptor) || (descriptor.dma_size == 0))
                {
                    continue;
                }

                CHECK_EQUAL(0ULL, descriptor.dma_size % 0x1000);
                CHECK_TRUE(descriptor.registers_size <= DEVICE_DMA_OFFSET);
                CHECK_TRUE(DEVICE_DMA_OFFSET + descriptor.dma_size <= USER_DEVICE_SLOT);
                with_dma_memory++;
            }
        }

        CHECK_TRUE(with_dma_memory != 0);
    }

    TEST(UserDeviceRegistryTests, EachDeviceHasItsOwnCapabilityBit)
    {
        DeviceCapabilities all = NO_DEVICE_CAPABILITIES;

        for (uint32_t id = 0; id < static_cast<uint32_t>(UserDeviceId::COUNT); id++)
        {
            const DeviceCapabilities bit = CapabilityFor(static_cast<UserDeviceId>(id));

            CHECK_EQUAL(0U, all & bit);
            all |= bit;
        }

        CHECK_EQUAL(1U, CapabilityFor(UserDeviceId::TEST_TIMER));
    }
}
