// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "task/start_information.h"

#include <string.h>

#include <bytes>

#include "platform/memory_model.h"
#include "platform/platform_info.h"
#include "services/secure_random.h"
#include "uapi/start_information.h"

namespace task
{
    static_assert((static_cast<uint32_t>(RPIBoardType::RPI3) == 3) && (static_cast<uint32_t>(RPIBoardType::RPI4) == 4) &&
                      (static_cast<uint32_t>(RPIBoardType::RPI5) == 5),
                  "programs are told the board's model number");

    TaskResultCodes MapStartInformation(AddressSpace &address_space, uint64_t argument, uint64_t heap_limit)
    {
        MemoryPagePointer page = MemoryModel::AllocateUserFrame(BYTES_4K);

        if (page == 0)
        {
            return TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK;
        }

        //  The program reads the whole page, so none of what it held before may stay.

        memset((uint8_t *)page, 0, BYTES_4K);

        StartInformation &information = *new ((uint8_t *)page) StartInformation{
            .size_ = sizeof(StartInformation),
            .abi_version_ = USER_ABI_VERSION,
            .argument_ = argument,
            .random_ = {},
            .board_type_ = static_cast<uint32_t>(GetPlatformInfo().GetBoardType()),
            .reserved_ = 0,
            .heap_limit_ = heap_limit,
            .stack_limit_ = USER_STACK_TOP - USER_STACK_BOTTOM,
        };

        SecureRandom(minstd::byte_region(information.random_));

        if (!address_space.MapPages(USER_START_BASE, page.Physical(), BYTES_4K, Stage2AccessPermission::EL1_READ_ONLY_EL0_READ_ONLY, false))
        {
            MemoryModel::ReleaseUserFrame(page, BYTES_4K);
            return TaskResultCodes::UNABLE_TO_MAP_USER_BINARY;
        }

        return TaskResultCodes::SUCCESS;
    }
}
