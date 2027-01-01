// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <array>

#include "asm_globals.h"

#include "platform/address_space_layout.h"
#include "platform/memory_manager.h"
#include "platform/memory_model.h"
#include "platform/platform_mmu.h"

class AddressSpace
{
public:
    static constexpr uint16_t KERNEL_ASID = 0;                  //  the empty table; never a task's

    struct OwnedBlock
    {
        uint64_t physical;
        uint64_t size;
    };

    static constexpr uint32_t MAX_OWNED_BLOCKS = 512;           //  ~8KB of bookkeeping per task

    AddressSpace() = default;
    ~AddressSpace();                                            //  releases every OwnedBlock

    AddressSpace(const AddressSpace &) = delete;
    AddressSpace &operator=(const AddressSpace &) = delete;

    //  Allocate an all-zero L1, take an ASID.

    bool Initialize();

    //  Maps [physical_base, physical_base + size) at user_va.  With take_ownership the block is
    //      recorded in owned_ and freed by ~AddressSpace; without it the caller keeps it and
    //      frees it after the space is gone -- for pages something else still reads through
    //      the kernel's own mapping, like a process's statistics, or for device registers.
    //      The pages must be unmapped: an installed space needs no TLB maintenance then.

    bool MapPages(uint64_t user_va, uint64_t physical_base, uint64_t size,
                  Stage2AccessPermission ap, bool executable, bool take_ownership = true,
                  MemoryAttribute attribute = MemoryAttribute::NORMAL);

    //  Unmaps pages mapped without take_ownership, on every core before it returns.  The space's own task only: another
    //      could find it being torn down.

    void UnmapPages(uint64_t user_va, uint64_t size);

    //  Of the page at user_va, whatever its memory type.

    bool IsMapped(uint64_t user_va) const;

    //  Allocates the tables a later MapPages() of the range needs, so that it can't fail for want of memory.

    bool PrepareTables(uint64_t user_va, uint64_t size);

    //  Demand paging.  Maps ONE zeroed 4KB frame, RW+XN, at the page containing user_va when
    //      that page is UNMAPPED and lies in the live heap [heap_base, heap_break_) or the stack
    //      [stack_bottom_, stack_top).  Returns false for anything else -- the guard gap, heap
    //      above the break, an already-mapped page -- or when a frame/table cannot be
    //      allocated.  The leaf is marked SoftwareDemandPaged and is NOT added to owned_;
    //      ~AddressSpace frees it by walking the tables.
    //
    //  The limits come from the owning TaskImpl; the space itself does not track them.

    struct DemandPagingLimits
    {
        uint64_t heap_break_;
        uint64_t stack_bottom_;
    };

    bool FaultInUserPage(uint64_t user_va, const DemandPagingLimits &limits);

    //  Software walk of THIS space's tables.  Returns false if user_va is unmapped OR
    //      outside [USER_SPACE_BASE, USER_SPACE_TOP).  This is how the kernel reads user
    //      memory without ever using a user VA itself.
    //
    //  Range-check FIRST, walk second, always: the walk must never be asked about a VA
    //      outside the window.


    bool Translate(uint64_t user_va, uint64_t &physical_out) const;

    //  Like Translate, but also rejects read-only and executable pages.
    bool TranslateForWrite(uint64_t user_va, uint64_t &physical_out) const;

    uint64_t TTBR0Value() const { return ((uint64_t)asid_ << 48) | l1_physical_; }   //  ASID [63:48], PHYSICAL L1 [47:0]

    //  What TTBR0 holds while a KERNEL task runs: MemoryModel::BootTTBR0Physical(), already
    //      published at boot as __boot_ttbr0_base.


    static uint64_t KernelTTBR0Value() { return __boot_ttbr0_base; }                  //  ASID 0

private:
    static constexpr uint32_t ENTRIES_PER_TABLE = 512;
    static constexpr uint64_t PAGE_SIZE = BYTES_4K;

    uint64_t *l1_ = nullptr;                                    //  kernel VA
    uint64_t l1_physical_ = 0;
    uint16_t asid_ = KERNEL_ASID;

    minstd::array<OwnedBlock, MAX_OWNED_BLOCKS> owned_;         //  the L1 and MapPages blocks; NOT L2/L3 tables or demand leaves
    uint32_t owned_count_ = 0;

    static uint16_t NextASID();

    //  Allocates and zeroes one 4KB table frame through MemoryModel::AllocateUserFrame and
    //      returns it as a kernel VA, or null on failure.  NOT recorded in owned_: every table hangs off one
    //      of the window's L1 slots and ~AddressSpace frees it by walking them.

    uint64_t *AllocateTable(uint64_t &physical_out);

    //  Walks down to the L3 entry for user_va, creating L2/L3 tables when create is true.
    //      Returns nullptr if the walk cannot continue.

    uint64_t *L3EntryFor(uint64_t user_va, bool create);
    const uint64_t *L3EntryFor(uint64_t user_va) const;
};
