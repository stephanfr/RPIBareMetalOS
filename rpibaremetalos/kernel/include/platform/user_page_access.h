// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "platform/platform_mmu.h"

//  Whether the kernel may copy to or from a user page, which it does through its own cached mapping of the frame.  Not
//      Device memory: a driver's register page has no such mapping, and one EL2 mediates would fault at EL1.  Not
//      non-cacheable memory either, the USB channel's: the copy and the driver would see different bytes.

constexpr bool KernelMayCopyThrough(MemoryAttribute attribute)
{
    return attribute == MemoryAttribute::NORMAL;
}
