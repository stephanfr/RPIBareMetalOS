// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "os_config.h"

#include <array>

#include "asm_globals.h"
#include "hypervisor_config.h"

#include "platform/address_space_layout.h"
#include "platform/memory_model.h"
#include "platform/mmu_manager.h"

//  Generic VMSAv8-64 stage-1 translation-table definitions.  These live at file scope
//      rather than inside AARCH64PlatformMemoryManager because AddressSpace builds user
//      page tables from exactly the same descriptors -- they describe the architecture,
//      not a board.  The board managers derive from that class and referred to them
//      unqualified, which still resolves unchanged.

typedef enum TableType : uint32_t
{
    BLOCK_TABLE = 1,
    PAGE_TABLE = 3
} TableType;

typedef enum MemoryAttribute : uint32_t
{
    DEVICE_NO_GATHER_NO_REORDER_NO_EARLY_WRITE_ACK = 0,
    DEVICE_NO_GATHER_NO_REORDER_EARLY_WRITE_ACK = 1,
    DEVICE_GATHER_REORDER_EARLY_WRITE_ACK = 2,
    NORMAL_NO_CACHING = 3,
    NORMAL = 4
} MemoryAttributes;

//  Stage-1 AP[2:1] (the name is historical).  The two EL0 encodings are what make a
//      user mapping expressible.  Every EL0-accessible mapping is written with
//      PXN = 1, and with UXN = 1 unless it is user text.

typedef enum Stage2AccessPermission : uint32_t
{
    EL1_READ_WRITE = 0,
    EL1_READ_WRITE_EL0_READ_WRITE = 1,
    EL1_READ_ONLY = 2,
    EL1_READ_ONLY_EL0_READ_ONLY = 3,
} Stage2AccessPermission;

typedef enum Stage2Sharability : uint32_t
{
    OUTER_SHAREABLE = 2, //			Outer shareable
    INNER_SHAREABLE = 3, //			Inner shareable
} Stage2Sharability;

typedef enum AccessFlag : uint32_t
{
    NOT_YET_ACCESSED = 0,
    ACCESSED = 1
} AccessFlag;

typedef union VMSAv8_64_DESCRIPTOR
{
    struct
    {
        TableType EntryType : 2; // @0-1		1 for a block table, 3 for a page table

        // These are only valid on BLOCK DESCRIPTOR

        MemoryAttribute MemAttr : 4;            // @2-5
        Stage2AccessPermission S2AP : 2;        // @6-7
        Stage2Sharability SH : 2;               // @8-9
        AccessFlag AF : 1;                      // @10      Access Flag - if zero, the MMU will fault on access

        uint64_t NonGlobalFlag : 1 = 0;         // @11		Indicates if a page should be visible in all address spaces, so the TLB should not be flushed on a context switch
        uint64_t Address : 36;                  // @12-47	36 Bits of address
        uint64_t _reserved48_50 : 3 = 0;        // @48-51	Set to 0
        uint64_t DBM : 1 = 0;                   // @51		Dirty Bit Management, set to zero
        uint64_t Contiguous : 1 = 0;            // @52		Contiguous flag, set to zero
        uint64_t PXN : 1 = 0;                   // @53		Privileged Execute Never, set to 0
        uint64_t UXN : 1 = 0;                   // @54		Unprivileged Execute Never, set to 0
        uint64_t SoftwareDemandPaged : 1 = 0;   // @55		Software use (ignored by the MMU): leaf frame was faulted in by AddressSpace::FaultInUserPage and is freed by the teardown walk
        uint64_t _reserved56_58 : 3 = 0;        // @56-58	Software use, set to 0

        // These are only valid on PAGE DESCRIPTOR

        uint64_t PXNTable : 1;                  // @59      Never allow execution from a lower EL level
        uint64_t XNTable : 1;                   // @60		Never allow translation from a lower EL level
                                                //		    enum {
                                                //			    APTABLE_NOEFFECT = 0,			// No effect
                                                //			    APTABLE_NO_EL0 = 1,				// Access at EL0 not permitted, regardless of permissions in subsequent levels of lookup
                                                //			    APTABLE_NO_WRITE = 2,			// Write access not permitted, at any Exception level, regardless of permissions in subsequent levels of lookup
                                                //			    APTABLE_NO_WRITE_EL0_READ = 3	// Write access not permitted,at any Exception level, Read access not permitted at EL0.
                                                //		    }
        uint64_t APTable : 2;                   // @61-62	AP Table control .. see enumerate options
        uint64_t NSTable : 1;                   // @63		Secure state, for accesses from Non-secure state this bit is RES0 and is ignored
    };
    uint64_t Raw64;                             // @0-63	Raw access to all 64 bits via this union
} VMSAv8_64_DESCRIPTOR;


class AARCH64PlatformMemoryManager : public MMUManager
{
    protected:
    //  The definition is at file scope (see above); this alias keeps the existing
    //      AARCH64PlatformMemoryManager::VMSAv8_64_DESCRIPTOR spelling working in the
    //      three board headers.

    using VMSAv8_64_DESCRIPTOR = ::VMSAv8_64_DESCRIPTOR;

public:

    AARCH64PlatformMemoryManager()
    {
        //  Get the memory size from the board revision
        //      Memory size is in bits 20 though 22

        uint32_t memory = (__board_version >> 20) & 0x07;

        switch (memory)
        {
        case 0:
            platform_memory_in_bytes_ = 256ULL * BYTES_1M;
            break;

        case 1:
            platform_memory_in_bytes_ = 512ULL * BYTES_1M;
            break;

        case 2:
            platform_memory_in_bytes_ = BYTES_1G;
            break;

        case 3:
            platform_memory_in_bytes_ = 2ULL * BYTES_1G;
            break;

        case 4:
            platform_memory_in_bytes_ = 4ULL * BYTES_1G;
            break;

        case 5:
            platform_memory_in_bytes_ = 8ULL * BYTES_1G;
            break;

        case 6:
            platform_memory_in_bytes_ = 16ULL * BYTES_1G;
            break;

            //  7 is not currently assigned by the revision-code spec.

        default:
            ParkCore();
            break;
        }
        
        //  Get the start of videocore memory and its size

        videocore_memory_start_ = (uint8_t *)((uint64_t)__videocore_memory_base);
        videocore_memory_size_ = (uint32_t)__videocore_memory_size_in_bytes;
    }

    uint64_t AllocatableMemoryTop() const override
    {
        return platform_memory_in_bytes_;
    }
    
    const uint64_t *KernelPageTableL1() const override
    {
        return kernel_page_table_;
    }

    uint32_t ReservedMemoryRegionCount() const override
    {
        return reserved_region_count_;
    }

    ReservedMemoryRegion ReservedMemoryRegionAt(uint32_t index) const override
    {
        return reserved_regions_[index];
    }

    //  The block below the page-table block.

    uint64_t HypervisorPoolPhysical() const override
    {
        return (page_table_block_ - 1) * level1_blocksize_;
    }

protected:

    uint32_t board_revision_;
    uint64_t platform_memory_in_bytes_;

    uint64_t number_of_pagetable_entries_;
    uint64_t level1_blocksize_;
    uint64_t level2_blocksize_;
    uint64_t granule_size_shift_;

    uint8_t *videocore_memory_start_;
    uint32_t videocore_memory_size_;

    uint64_t videocore_memory_start_block_;
    uint64_t dma_block_;
    uint64_t page_table_block_;

    uint64_t *kernel_page_table_;
    VMSAv8_64_DESCRIPTOR *Stage2map1to1_;

    //  Both values are read by secondary cores with their MMU and caches OFF, so both must
    //      be PHYSICAL (R1) and both must be pushed to DRAM.
    //
    //  TTBR0 at boot is MemoryModel's empty user table; start.S installs the published value.

    void PublishBootPageTableBases(uint64_t kernel_page_table_va)
    {
        __kernel_page_table_base = KernelVirtualAddressToPhysical(kernel_page_table_va);

        __boot_ttbr0_base = MemoryModel::BootTTBR0Physical();

        asm volatile("dc civac, %0" ::"r"(&__kernel_page_table_base) : "memory");
        asm volatile("dc civac, %0" ::"r"(&__boot_ttbr0_base) : "memory");
        asm volatile("dsb sy" ::: "memory");
    }

    //  Normal non-cacheable, for memory something else reads and writes uncached: the DMA block (the VideoCore) and
    //      the hypervisor pool (EL2, MMU off).  A cacheable mapping would let speculative reads bring stale lines back.

    void MapUncachedBlock(uint64_t block)
    {
        Stage2map1to1_[block] = (VMSAv8_64_DESCRIPTOR){
            .EntryType = TableType::BLOCK_TABLE,
            .MemAttr = MemoryAttribute::NORMAL_NO_CACHING,
            .S2AP = Stage2AccessPermission::EL1_READ_WRITE,
            .SH = Stage2Sharability::INNER_SHAREABLE,
            .AF = AccessFlag::ACCESSED,
            .Address = (uintptr_t)block << granule_size_shift_,
        };
    }

    //  Last in every board's constructor: whatever mapped a block, EL0 executes none of them and EL1 only those holding
    //      kernel code.  The kernel's data in those same 2 MB blocks stays executable at EL1.

    void RestrictExecution()
    {
        const uint64_t first_code_block = KernelVirtualAddressToPhysical((uint64_t)&__start) / level1_blocksize_;
        const uint64_t last_code_block = (KernelVirtualAddressToPhysical((uint64_t)&__text_end) - 1) / level1_blocksize_;

        for (uint64_t i = 0; i < number_of_pagetable_entries_; i++)
        {
            if (Stage2map1to1_[i].EntryType == TableType::BLOCK_TABLE)
            {
                Stage2map1to1_[i].UXN = 1;
                Stage2map1to1_[i].PXN = ((i < first_code_block) || (i > last_code_block)) ? 1 : 0;
            }

            //  The first level holds tables, and on the Pi 5 1 GB device blocks too.

            VMSAv8_64_DESCRIPTOR first_level;
            first_level.Raw64 = kernel_page_table_[i];

            if (first_level.EntryType == TableType::BLOCK_TABLE)
            {
                first_level.UXN = 1;
                first_level.PXN = 1;
                kernel_page_table_[i] = first_level.Raw64;
            }
        }
    }

    //  Each board's constructor declares its own carve-outs once its block
    //      layout is computed.  Overlapping regions are harmless -- MemoryManager
    //      only marks pages occupied, so marking one twice costs nothing.

    void AddReservedRegion(uint64_t base, uint64_t size)
    {
        if (reserved_region_count_ < MAX_RESERVED_MEMORY_REGIONS)
        {
            reserved_regions_[reserved_region_count_++] = ReservedMemoryRegion{base, size};
        }
        else
        {
            ParkCore();
        }
    }

    //  The hypervisor pool, the page-table block, the DMA block and VideoCore's own
    //      memory are placed contiguously by every board (dma = videocore_start - 1
    //      block, page_table = dma - 1, pool = page_table - 1), so they are one run.

    void AddStandardReservedRegions()
    {
        static_assert(HYPERVISOR_POOL_SIZE == BYTES_1M * 2, "the pool is one level-1 block");

        const uint64_t base = HypervisorPoolPhysical();
        const uint64_t top = (uint64_t)videocore_memory_start_ + videocore_memory_size_;

        AddReservedRegion(base, top - base);
    }

    minstd::array<ReservedMemoryRegion, MAX_RESERVED_MEMORY_REGIONS> reserved_regions_;
    uint32_t reserved_region_count_ = 0;
};
