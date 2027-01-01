// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "hypervisor_internal.h"
#include "hypervisor_update.h"

#include "cpu_part_nums.h"

#define BCM2712_GPIO_DATA 0x107D508504ull
#define BCM2712_WL_ON (1ull << 28)

//  The kernel made the pin an output before stage-2 went on.  Its calls come from one task, so nothing orders two cores'.

uint64_t HypervisorWiFiPower(HypervisorFrame *frame)
{
    const uint64_t on = frame->x[1];

    int64_t result = HVC_SUCCESS;
    uint64_t pins;

    if (HYP_STATE->board != RPI_BOARD_ENUM_RPI5)
    {
        result = HVC_NOT_SUPPORTED;
    }
    else if (on > 1)
    {
        result = HVC_INVALID_PARAMETER;
    }
    else if (HypDeviceLoad(BCM2712_GPIO_DATA, 4, &pins) ||
             HypDeviceStore(BCM2712_GPIO_DATA, 4, on ? (pins | BCM2712_WL_ON) : (pins & ~BCM2712_WL_ON)))
    {
        result = HVC_DEVICE_FAULT;
    }

    frame->x[0] = (uint64_t)result;

    return HYP_EXIT_ERET;
}
