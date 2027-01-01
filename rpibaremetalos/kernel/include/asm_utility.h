// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

extern "C"
{
    void EnableMMUTables(uint64_t map1to1, uint64_t virtalmap);

    //  Core 0 only, once, with interrupts masked and the early tables in use.  Both are PHYSICAL.

    void ReplaceEarlyPageTables(uint64_t empty_ttbr0, uint64_t kernel_ttbr1);

    //  From here on this core executes nothing it could write (SCTLR_EL1.WXN).  Not under the early tables, where the
    //      kernel's code is writable.

    void ForbidWritableExecution();

    //  Installs a task's TTBR0.  ASID in [63:48], PHYSICAL L1 base in [47:0].  The ASID is
    //      what makes this cheap -- no TLB maintenance is needed on the switch itself.

    void SwitchUserAddressSpace(uint64_t ttbr0_value);
    uint32_t ARMaddrToGPUaddr(void *ARMaddress);    void *GPUaddrToARMaddr(uint32_t GPUaddress);
    void *GetPhysicalAddress(void *virtual_address);

    void CPUTicksDelay(uint64_t ticks);

    void ParkCore();

    //  Issues an SMC to whoever owns EL3 - our supervisor on RPi3/RPi4, the firmware on
    //      RPi5.  SMCCC puts the function ID and up to three arguments in x0-x3 and returns
    //      the result in x0, which is exactly the AAPCS64 mapping, so kernel/src/asm/psci_call.S is
    //      one smc and one ret.
    //
    //  PSCI requires unused arguments to be zero, hence the defaults - a caller that needs
    //      none writes PSCICall(PSCI_SYSTEM_OFF) and the zeros are materialised at the call
    //      site.

    int64_t PSCICall(uint64_t function_id,
                     uint64_t arg0 = 0,
                     uint64_t arg1 = 0,
                     uint64_t arg2 = 0);
}

#define INVALIDATE_CACHE_LINE(address) asm volatile("dc cvau, %0" : : "r"(address) : "memory")
#define INSTRUCTION_CACHE_BARRIER asm volatile("isb sy")
#define SEND_EVENT asm volatile("sev")
#define WAIT_FOR_EVENT asm volatile("wfe")
#define WAIT_FOR_INTERRUPT asm volatile("wfi")

#define EnableIRQs() asm volatile("msr daifclr, #2")
#define DisableIRQs() asm volatile("msr daifset, #2")

inline bool AreIRQsEnabled()
{
    uint64_t daif;
    asm volatile("mrs %0, daif" : "=r"(daif));
    return (daif & (1UL << 7)) == 0;
}

//  For code that may be entered with IRQs either masked or unmasked: pass the result to RestoreIRQs().

inline uint64_t SaveAndDisableIRQs()
{
    uint64_t daif;
    asm volatile("mrs %0, daif" : "=r"(daif));
    asm volatile("msr daifset, #2" ::: "memory");
    return daif;
}

inline void RestoreIRQs(uint64_t daif)
{
    asm volatile("msr daif, %0" ::"r"(daif) : "memory");
}

//  Inline ASM functions

inline uint32_t GetCoreID()
{
    uint64_t mpidr;
    asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    //  A53/A72 (RPi3/4): core index in Aff0 (bits 1:0), Aff1=0.
    //  A76 (RPi5, DynamIQ): core index in Aff1 (bits 15:8), Aff0=0.
    //  OR-ing them together gives the correct core number on both topologies.
    return static_cast<uint32_t>(((mpidr >> 8) & 0xFF) | (mpidr & 3));
}

inline void *GetTaskContext()
{
    void *task;

    //  TPIDR_EL1 only.  TPIDRRO_EL0 is readable at EL0 and holds an opaque per-task id.
    //      Both registers are saved/restored by KernelEntry/KernelExit and SwitchCPUState,
    //      so this is a straight substitution.

    asm volatile(
        "mrs %0, tpidr_el1"
        : "=r"(task));

    return task;
}

inline void *GetStackPointer()
{
    void *sp;
    asm volatile("mov %0, sp" : "=r"(sp));
    return sp;
}

inline uint32_t GetExceptionLevel()
{
    uint32_t el;

    asm volatile(
        "mrs %0, CurrentEL\n\t"
        "lsr %0, %0, #2"
        : "=r"(el));

    return el;
}

//  The system counter frequency, in Hz.  EVERY timed wait in the OS derives from this --
//      PhysicalTimer::Wait(), the 50ms scheduling quantum, the EMMC poll loops -- and nothing
//      validates it.  Expect 19200000 on RPi3/RPi4 and 54000000 on RPi5.

inline uint64_t GetCounterFrequency()
{
    uint64_t counter_frequency;

    asm volatile("mrs %0, cntfrq_el0" : "=r"(counter_frequency));

    return counter_frequency;
}

//  Data cache maintenance by address to the point of coherency, for memory read or written without the caches: by EL2
//      with its MMU off, or by the VideoCore.  Each ends with a dsb sy, so the maintenance is complete on return.

inline uint64_t SmallestDataCacheLineSize()
{
    uint64_t ctr;

    asm volatile("mrs %0, ctr_el0" : "=r"(ctr));

    return 4ull << ((ctr >> 16) & 0xF); //  CTR_EL0.DminLine, log2 of words
}

inline void CleanToPointOfCoherency(uintptr_t start, size_t length)
{
    const uint64_t line_size = SmallestDataCacheLineSize();

    for (uintptr_t line = start & ~(line_size - 1); line < start + length; line += line_size)
    {
        asm volatile("dc cvac, %0" ::"r"(line) : "memory");
    }

    asm volatile("dsb sy" ::: "memory");
}

inline void CleanAndInvalidateToPointOfCoherency(uintptr_t start, size_t length)
{
    const uint64_t line_size = SmallestDataCacheLineSize();

    for (uintptr_t line = start & ~(line_size - 1); line < start + length; line += line_size)
    {
        asm volatile("dc civac, %0" ::"r"(line) : "memory");
    }

    asm volatile("dsb sy" ::: "memory");
}
