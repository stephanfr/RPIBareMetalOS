// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  EL2's translation tables (hypervisor_mmu.h), built by the assembler.  Level 1 maps 1 GB blocks, level 2 the first
//      gigabyte's 2 MB blocks, level 3 the first 2 MB's pages.

#include "hypervisor_config.h"
#include "hypervisor_mmu.h"

#define DESCRIPTOR_BLOCK 1
#define DESCRIPTOR_TABLE 3
#define DESCRIPTOR_PAGE 3

#define ACCESS_FLAG (1 << 10)
#define INNER_SHAREABLE (3 << 8)
#define ATTRIBUTE_DEVICE (0 << 2)
#define ATTRIBUTE_NORMAL (1 << 2)
#define ATTRIBUTE_NON_CACHEABLE (2 << 2)
#define EXECUTE_NEVER (1 << 54)

#define DEVICE (EXECUTE_NEVER | ACCESS_FLAG | ATTRIBUTE_DEVICE)
#define NORMAL (ACCESS_FLAG | INNER_SHAREABLE | ATTRIBUTE_NORMAL)
#define NON_CACHEABLE (ACCESS_FLAG | ATTRIBUTE_NON_CACHEABLE)

#define REGION_FIRST_PAGE (HYPERVISOR_LOAD_ADDRESS >> 12)
#define REGION_END_PAGE ((HYPERVISOR_LOAD_ADDRESS + HYPERVISOR_REGION_SIZE) >> 12)

.section ".el2_tables", "a"

.balign 4096
.globl __hyp_el2_tables
__hyp_el2_tables:

Level1:
    .quad   Level2 + DESCRIPTOR_TABLE
    .set    gigabyte, 1
    .rept   510
    .quad   (gigabyte << 30) | DEVICE | DESCRIPTOR_BLOCK
    .set    gigabyte, gigabyte + 1
    .endr
    .quad   0                                   //  HYPERVISOR_EL2_FAULT_ADDRESS

Level2:
    .quad   Level3 + DESCRIPTOR_TABLE
    .set    block, 1
    .rept   511
    .quad   (block << 21) | DEVICE | DESCRIPTOR_BLOCK
    .set    block, block + 1
    .endr

Level3:
    .set    page, 0
    .rept   512
    .if     page < REGION_FIRST_PAGE
    .quad   (page << 12) | DEVICE | DESCRIPTOR_PAGE
    .elseif page < REGION_END_PAGE
    .quad   (page << 12) | NORMAL | DESCRIPTOR_PAGE
    .else
    .quad   (page << 12) | NON_CACHEABLE | DESCRIPTOR_PAGE  //  the kernel's start.S runs here at EL2
    .endif
    .set    page, page + 1
    .endr
