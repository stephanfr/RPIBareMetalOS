// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/management.h"

#include <array>
#include <string_view>

#include "cli/kernel_commands.h"
#include "devices/power_manager.h"
#include "task/task_impl.h"
#include "task/user_access.h"
#include "uapi/management.h"
#include "uapi/system_calls.h"

namespace
{
    int StartCommand(const task::TaskImpl &task, uint64_t request, uint64_t length)
    {
        minstd::array<char, MANAGEMENT_COMMAND_MAX> text;

        if ((length == 0) || (length > text.size()))
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        if (!task::CopyToKernelSpaceFromUserSpace(text.data(), request, length))
        {
            return MANAGEMENT_BAD_ADDRESS;
        }

        return cli::StartKernelCommand(minstd::string_view(text.data(), length), task.ID()) ? MANAGEMENT_SUCCESS : MANAGEMENT_BUSY;
    }
} // namespace

int Manage(const task::TaskImpl &task, uint32_t operation, uint64_t request, uint64_t length)
{
    if (!task.HasSystemRights(SYSTEM_CONTROL))
    {
        return SYS_NOT_PERMITTED;
    }

    switch (operation)
    {
    case MANAGEMENT_HALT:
        PowerManager().Halt();
        return MANAGEMENT_SUCCESS;

    case MANAGEMENT_REBOOT:
        PowerManager().Reboot();
        return MANAGEMENT_SUCCESS;

    case MANAGEMENT_START_COMMAND:
        return StartCommand(task, request, length);

    case MANAGEMENT_COMMAND_RUNNING:
        return cli::KernelCommandRunning(task.ID()) ? 1 : 0;

    default:
        return MANAGEMENT_BAD_REQUEST;
    }
}
