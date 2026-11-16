// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  HypervisorInstall(x0 = board, x1 = core, x2 = mode) -> x0 = 0 on success.
//
//  Called at EL2 with SP_EL2 undefined and DAIF masked: from start.S on every core and every entry, with the MMU off;
//      from a live update's trampoline with it off (an image from before EL2 used it) or on.  Preserves x19-x29.
//      Leaves EL2's MMU and data cache on, SP_EL2 on this core's own stack and VBAR_EL2 on the hypervisor's vectors.

#include "hypervisor_config.h"
#include "hypervisor_mmu.h"

.section ".text", "ax", %progbits

.globl HypervisorInstall
HypervisorInstall:
    cmp     x1, #MAX_CORES
    b.hs    1f

    //  The MMU goes on before this core touches its stack.  First the region is cleaned and invalidated: a cacheable
    //      alias (the kernel's, before stage-2) may have left a stale line of what EL2 wrote uncached.  A dirty line
    //      there can only be another core's EL2, already cached, so writing it back loses nothing.

    mrs     x9, SCTLR_EL2
    tbnz    x9, #0, 3f

    mrs     x10, CTR_EL0
    ubfx    x10, x10, #16, #4                   //  DminLine: log2 of the line size in words
    mov     x11, #4
    lsl     x11, x11, x10
    ldr     x9, =HYPERVISOR_LOAD_ADDRESS
    ldr     x12, =(HYPERVISOR_LOAD_ADDRESS + HYPERVISOR_REGION_SIZE)

2:  dc      civac, x9
    add     x9, x9, x11
    cmp     x9, x12
    b.lo    2b
    dsb     sy

    tlbi    alle2
    dsb     sy

    ldr     x9, =MAIR_EL2_VALUE
    msr     MAIR_EL2, x9
    ldr     x9, =TCR_EL2_VALUE
    msr     TCR_EL2, x9
    ldr     x9, =HYPERVISOR_EL2_TABLES_ADDRESS
    msr     TTBR0_EL2, x9
    isb

    ldr     x9, =SCTLR_EL2_VALUE
    msr     SCTLR_EL2, x9
    isb

3:  msr     SPSel, #1
    adrp    x9, __hyp_stacks_top
    add     x9, x9, :lo12:__hyp_stacks_top
    mov     x10, #HYPERVISOR_STACK_SIZE
    msub    x9, x10, x1, x9                     //  top - size * core
    mov     sp, x9

    stp     x29, x30, [sp, #-16]!

    adrp    x9, __hyp_vectors
    add     x9, x9, :lo12:__hyp_vectors
    msr     VBAR_EL2, x9
    isb

    bl      HypervisorInstallCore

    ldp     x29, x30, [sp], #16
    ret

1:
    mov     x0, #1
    ret
