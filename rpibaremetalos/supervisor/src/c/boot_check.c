// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "boot_check.h"

#include "boot_bundle_config.h"
#include "cpu_part_nums.h"
#include "hypervisor_config.h"
#include "kernel_image_config.h"
#include "psci.h"
#include "signed_image.h"
#include "signing_keys.h"

extern uint64_t IdentifyBoardType(void); //  ../kernel/src/asm/identify_board_type.S

//  In .data, as the supervisor has no .bss.  The caches are off, so a store is seen by every core.

static volatile uint32_t images_verified __attribute__((section(".data"))) = 0;
static uint64_t check_ticks[SIGNED_IMAGE_TYPE_KERNEL + 1] __attribute__((section(".data"))) = {0};

static uint64_t CounterTicks(void)
{
    uint64_t ticks;

    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(ticks));

    return ticks;
}

static volatile uint32_t *Register(uint64_t address)
{
    return (volatile uint32_t *)(uintptr_t)address;
}

//  The Pi 3 and Pi 4 start with their system counter divided down.  This is the setting the kernel makes later
//      (setup_physical_timer.S), needed here for the times and the blinking to be right.

static void SetCounterToFullSpeed(uint64_t board)
{
    if ((board == RPI_BOARD_ENUM_RPI3) || (board == RPI_BOARD_ENUM_RPI4))
    {
        const uint64_t arm_local = (board == RPI_BOARD_ENUM_RPI3) ? 0x40000000 : 0xFF800000;

        *Register(arm_local) = 0;              //  counts the crystal, by 1
        *Register(arm_local + 8) = 0x80000000; //  divided by 1
        __asm__ volatile("dsb sy");
    }
}

//  The board's green LED.  A Pi 3B without the '+' has it behind the firmware, and shows nothing.

static void SetLed(uint64_t board, uint32_t on)
{
    switch (board)
    {
    case RPI_BOARD_ENUM_RPI3: //  GPIO 29
        *Register(0x3F200008) = (*Register(0x3F200008) & ~(7u << 27)) | (1u << 27);
        *Register(on ? 0x3F20001C : 0x3F200028) = 1u << 29;
        break;

    case RPI_BOARD_ENUM_RPI4: //  GPIO 42
        *Register(0xFE200010) = (*Register(0xFE200010) & ~(7u << 6)) | (1u << 6);
        *Register(on ? 0xFE200020 : 0xFE20002C) = 1u << 10;
        break;

    case RPI_BOARD_ENUM_RPI5: //  pin 9 of the BCM2712's always-on GPIO, active low
    {
        const uint32_t data = *Register(0x107D517C04);

        *Register(0x107D517C08) &= ~(1u << 9);
        *Register(0x107D517C04) = on ? (data & ~(1u << 9)) : (data | (1u << 9));
        break;
    }

    default:
        break;
    }
}

static void WaitMilliseconds(uint64_t board, uint32_t milliseconds)
{
    const uint64_t ticks_per_millisecond = (board == RPI_BOARD_ENUM_RPI3) ? 19200 : 54000;
    const uint64_t start = CounterTicks();

    while ((CounterTicks() - start) < ticks_per_millisecond * milliseconds)
    {
    }
}

//  Where a refused boot stops, on core 0.  There is no console yet, so the LED blinks in groups: 2 for the hypervisor,
//      3 for the kernel.

__attribute__((noreturn, noinline)) static void MonitorBootRefused(uint32_t blinks)
{
    const uint64_t board = IdentifyBoardType();

    for (;;)
    {
        for (uint32_t i = 0; i < blinks; i++)
        {
            SetLed(board, 1);
            WaitMilliseconds(board, 200);
            SetLed(board, 0);
            WaitMilliseconds(board, 200);
        }

        WaitMilliseconds(board, 1200);
    }
}

static uint32_t Verify(uint64_t address, uint64_t available, const SignedImagePolicy *policy)
{
    SignedImageInfo info;

    const uint64_t start = CounterTicks();
    const SignedImageResult result = SignedImageVerify((const uint8_t *)(uintptr_t)address, available, policy, &info);

    check_ticks[policy->type] = CounterTicks() - start;

    return result == SIGNED_IMAGE_SUCCESS;
}

//  Copies the bundle's hypervisor to where it runs, and checks it there: the copy is what will run.  Its length isn't
//      trusted until then.

static uint32_t PlaceHypervisor(const SignedImagePolicy *policy)
{
    const volatile uint64_t *source = (const volatile uint64_t *)(uintptr_t)BOOT_BUNDLE_ADDRESS;
    volatile uint64_t *destination = (volatile uint64_t *)(uintptr_t)HYPERVISOR_LOAD_ADDRESS;
    const uint64_t length = source[(HYPERVISOR_HDR_SIGNED + SIGNED_IMAGE_HDR_LENGTH) / sizeof(uint64_t)];

    if (length > HYPERVISOR_IMAGE_MAX)
    {
        return 0;
    }

    for (uint64_t i = 0; i < (length + sizeof(uint64_t) - 1) / sizeof(uint64_t); i++)
    {
        destination[i] = source[i];
    }

    return Verify(HYPERVISOR_LOAD_ADDRESS, length, policy);
}

void MonitorBootCheck(uint64_t core)
{
    if (core != 0)
    {
        while (!images_verified)
        {
            __asm__ volatile("wfe");
        }

        return;
    }

    static const SignedImagePolicy HYPERVISOR_POLICY = {.type = SIGNED_IMAGE_TYPE_HYPERVISOR,
                                                        .header_offset = HYPERVISOR_HDR_SIGNED,
                                                        .minimum_version = HYPERVISOR_MINIMUM_VERSION,
                                                        .key_count = SIGNING_KEY_COUNT,
                                                        .keys = SIGNING_KEYS};

    static const SignedImagePolicy KERNEL_POLICY = {.type = SIGNED_IMAGE_TYPE_KERNEL,
                                                    .header_offset = KERNEL_HDR_SIGNED,
                                                    .minimum_version = KERNEL_MINIMUM_VERSION,
                                                    .key_count = SIGNING_KEY_COUNT,
                                                    .keys = SIGNING_KEYS};

    SetCounterToFullSpeed(IdentifyBoardType());

    if (!PlaceHypervisor(&HYPERVISOR_POLICY))
    {
        MonitorBootRefused(2);
    }

    if (!Verify(KERNEL_LOAD_ADDRESS, KERNEL_IMAGE_MAX, &KERNEL_POLICY))
    {
        MonitorBootRefused(3);
    }

    images_verified = 1;

    __asm__ volatile("dsb sy\n\tsev");
}

int64_t MonitorBootCheckTicks(uint64_t image_type)
{
    if ((image_type != SIGNED_IMAGE_TYPE_HYPERVISOR) && (image_type != SIGNED_IMAGE_TYPE_KERNEL))
    {
        return PSCI_RET_NOT_SUPPORTED;
    }

    return (int64_t)check_ticks[image_type];
}
