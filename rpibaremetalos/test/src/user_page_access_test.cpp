// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "platform/user_page_access.h"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UserPageAccessTests)
    {};
#pragma GCC diagnostic pop

    TEST(UserPageAccessTests, OnlyCachedMemoryIsCopiedThrough)
    {
        CHECK_TRUE(KernelMayCopyThrough(MemoryAttribute::NORMAL));

        CHECK_FALSE(KernelMayCopyThrough(MemoryAttribute::NORMAL_NO_CACHING));
        CHECK_FALSE(KernelMayCopyThrough(MemoryAttribute::DEVICE_NO_GATHER_NO_REORDER_NO_EARLY_WRITE_ACK));
        CHECK_FALSE(KernelMayCopyThrough(MemoryAttribute::DEVICE_NO_GATHER_NO_REORDER_EARLY_WRITE_ACK));
        CHECK_FALSE(KernelMayCopyThrough(MemoryAttribute::DEVICE_GATHER_REORDER_EARLY_WRITE_ACK));
    }
}
