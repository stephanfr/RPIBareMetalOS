// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <platform/platform_mmu.h>

class RPI4BMemoryManager : public AARCH64PlatformMemoryManager
{

    using VMSAv8_64_DESCRIPTOR = AARCH64PlatformMemoryManager::VMSAv8_64_DESCRIPTOR;

public:
    RPI4BMemoryManager();

    void *DMAUncachedMemoryBase() const override
    {
        return (void *)PhysicalToKernelVirtualAddress(dma_block_ * level1_blocksize_);
    }

    void *ARMToGPUAddress(void *ARMaddress) const override
    {
        return (void *)(KernelVirtualAddressToPhysical((uintptr_t)ARMaddress) | 0xC0000000);
    }

private:

};
