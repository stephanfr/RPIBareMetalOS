// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "task/tasks.h"

namespace task
{
    //  Whether a task's pointers are the kernel's own.  A process is never trusted, its address space gone or never
    //      made included: a missing address space alone doesn't make a task the kernel's.

    constexpr bool IsTrustedAsKernel(Task::TaskType type, bool has_address_space)
    {
        switch (type)
        {
        case Task::TaskType::CORE_MAIN_TASK:
        case Task::TaskType::KERNEL_TASK:
        case Task::TaskType::IDLE_TASK:
            return !has_address_space;

        case Task::TaskType::USER_TASK:
        case Task::TaskType::SERVICE_TASK:
            return false;
        }

        return false;
    }
}
