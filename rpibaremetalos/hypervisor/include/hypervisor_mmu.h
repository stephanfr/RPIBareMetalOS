// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  EL2's stage-1 translation: an identity map, 4 KB granule, 39-bit addresses walked from level 1.  The hypervisor's
//      region is Normal write-back memory, so EL2's stacks, state and code are cached.  Nothing else is: the kernel's
//      RAM, the pool and the devices see the uncached accesses they did with the MMU off, and the kernel's cache
//      maintenance for EL2 is unchanged.  The rest of the first 2 MB is Normal non-cacheable and executable, because
//      the kernel's start.S runs there at EL2 after the install; everything else is Device-nGnRnE.
//
//  The tables are in the image (hypervisor_el2_tables.S) at a fixed address, and their content doesn't depend on the
//      board.  A live update copies the new image over them while every core still walks them, so every image must
//      carry the same tables at the same place: UPDATE_COMMIT refuses one that doesn't, with HVC_IMAGE_REJECTED, and
//      aborts the update.
//
//  Included by assembly and the linker script: macros only.

#include "hypervisor_config.h"

#define HYPERVISOR_EL2_TABLES_ADDRESS (HYPERVISOR_LOAD_ADDRESS + 0x1000)
#define HYPERVISOR_EL2_TABLES_SIZE 0x3000 //  levels 1, 2 and 3

//  Left unmapped, so a load from it takes a translation fault: no device or RAM is ever there.

#define HYPERVISOR_EL2_FAULT_ADDRESS 0x7FC0000000

//  Index 0 Device-nGnRnE, index 1 Normal write-back read and write allocate, index 2 Normal non-cacheable.

#define MAIR_EL2_VALUE 0x44FF00

//  T0SZ 25, walks inner and outer write-back write-allocate, inner shareable, 4 KB granule, 40-bit PA, RES1 bits 23
//      and 31.

#define TCR_EL2_VALUE 0x80823519

//  RES1 bits, the instruction cache, the data cache and the MMU.  Alignment checks stay off.

#define SCTLR_EL2_VALUE 0x30C51835
