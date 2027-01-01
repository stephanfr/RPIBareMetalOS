// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The devices a driver process may be given, per board: what sc_DeviceOpen looks a name up in.  Pure data and
//      lookup, so the host tests compile it.

#include <stdint.h>

#include <optional>
#include <string_view>

#include "isr/isr.h"
#include "platform/board_type.h"
#include "task/id_set.h"

typedef enum class UserDeviceId : uint32_t
{
#ifdef WITH_TESTS
    TEST_TIMER,
#endif
    HW_RNG,
    CONSOLE_UART,
    SD_CARD,
    WIFI_SDIO,
    USB,
    FRAMEBUFFER,

    COUNT
} UserDeviceId;

using UserDeviceSet = IdSet<UserDeviceId>;

struct UserDeviceDescriptor
{
    UserDeviceId id;
    const char *name;
    uint64_t registers_physical;        //  page aligned
    uint64_t registers_size;            //  whole pages, at most USER_DEVICE_SLOT, or for the framebuffer USER_FRAMEBUFFER_SIZE
    Interrupts interrupt;               //  NO_SUCH_INTERRUPT when it has none
    uint64_t dma_size = 0;              //  whole pages of memory for its DMA (uapi/user_devices.h)
};

//  False when 'board' has no device of that name.

bool FindUserDevice(RPIBoardType board, const char *name, UserDeviceDescriptor &descriptor);

bool FindUserDevice(RPIBoardType board, UserDeviceId id, UserDeviceDescriptor &descriptor);

//  By its name on any board: the hardware RNG has one name on the Pi 3 and another on the rest.

minstd::optional<UserDeviceId> FindUserDeviceId(minstd::string_view name);

//  Its name on 'board', or if that has none, on another.

minstd::string_view UserDeviceName(RPIBoardType board, UserDeviceId id);
