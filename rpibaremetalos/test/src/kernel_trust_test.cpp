// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <initializer_list>

#include "task/kernel_trust.h"

namespace
{
    using TaskType = task::Task::TaskType;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(KernelTrustTests)
    {};
#pragma GCC diagnostic pop

    TEST(KernelTrustTests, KernelTasksAreTrustedUntilTheyHaveAnAddressSpace)
    {
        for (const TaskType type : {TaskType::CORE_MAIN_TASK, TaskType::KERNEL_TASK, TaskType::IDLE_TASK})
        {
            CHECK_TRUE(task::IsTrustedAsKernel(type, false));
            CHECK_FALSE(task::IsTrustedAsKernel(type, true));
        }
    }

    TEST(KernelTrustTests, ProcessesAreNeverTrustedEvenWithoutAnAddressSpace)
    {
        for (const TaskType type : {TaskType::USER_TASK, TaskType::SERVICE_TASK})
        {
            CHECK_FALSE(task::IsTrustedAsKernel(type, false));
            CHECK_FALSE(task::IsTrustedAsKernel(type, true));
        }
    }

    TEST(KernelTrustTests, AnUnknownTypeIsNotTrusted)
    {
        CHECK_FALSE(task::IsTrustedAsKernel(static_cast<TaskType>(99), false));
    }
}
