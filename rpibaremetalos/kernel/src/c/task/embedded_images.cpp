// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "task/embedded_images.h"

#include <string.h>

extern "C" const uint8_t __embedded_test_echo_start[];
extern "C" const uint8_t __embedded_test_echo_end[];
extern "C" const uint8_t __embedded_test_echo_altered_start[];
extern "C" const uint8_t __embedded_test_echo_altered_end[];
extern "C" const uint8_t __embedded_hw_rng_start[];
extern "C" const uint8_t __embedded_hw_rng_end[];
extern "C" const uint8_t __embedded_console_start[];
extern "C" const uint8_t __embedded_console_end[];
extern "C" const uint8_t __embedded_sd_card_start[];
extern "C" const uint8_t __embedded_sd_card_end[];
extern "C" const uint8_t __embedded_test_nic_start[];
extern "C" const uint8_t __embedded_test_nic_end[];
extern "C" const uint8_t __embedded_wifi_start[];
extern "C" const uint8_t __embedded_wifi_end[];
extern "C" const uint8_t __embedded_usb_start[];
extern "C" const uint8_t __embedded_usb_end[];
extern "C" const uint8_t __embedded_update_test_valid_start[];
extern "C" const uint8_t __embedded_update_test_valid_end[];
extern "C" const uint8_t __embedded_update_test_old_start[];
extern "C" const uint8_t __embedded_update_test_old_end[];
extern "C" const uint8_t __embedded_update_test_kernel_start[];
extern "C" const uint8_t __embedded_update_test_kernel_end[];

namespace
{
    constexpr size_t MAX_NAME_LENGTH = 64;

    //  Static, of link-time constants only, so no code builds it.  Built on the stack, GCC 13 zero-filled it with
    //      16-byte stores at an 8-byte-aligned address despite -mstrict-align, which faults with strict_align=1.

    struct ImageBounds
    {
        const char *name;
        const uint8_t *start;
        const uint8_t *end;
    };

    const ImageBounds IMAGES[] = {
        {"test_echo.drv", __embedded_test_echo_start, __embedded_test_echo_end},
        {"test_echo_altered.drv", __embedded_test_echo_altered_start, __embedded_test_echo_altered_end},
        {"hw_rng.drv", __embedded_hw_rng_start, __embedded_hw_rng_end},
        {"console.drv", __embedded_console_start, __embedded_console_end},
        {"sd_card.drv", __embedded_sd_card_start, __embedded_sd_card_end},
        {"test_nic.drv", __embedded_test_nic_start, __embedded_test_nic_end},
        {"wifi.drv", __embedded_wifi_start, __embedded_wifi_end},
        {"usb.drv", __embedded_usb_start, __embedded_usb_end},
        {"update_test_valid.bin", __embedded_update_test_valid_start, __embedded_update_test_valid_end},
        {"update_test_old.bin", __embedded_update_test_old_start, __embedded_update_test_old_end},
        {"update_test_kernel.bin", __embedded_update_test_kernel_start, __embedded_update_test_kernel_end},
    };
} // namespace

bool FindEmbeddedImage(const char *name, EmbeddedImage &image)
{
    for (const ImageBounds &candidate : IMAGES)
    {
        if (strncmp(name, candidate.name, MAX_NAME_LENGTH) == 0)
        {
            image.name = candidate.name;
            image.image = candidate.start;
            image.size = static_cast<size_t>(candidate.end - candidate.start);
            return true;
        }
    }

    return false;
}
