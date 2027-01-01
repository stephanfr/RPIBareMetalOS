// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "os_config.h"
#include "os_memory_config.h"
#include "uapi/user_address_space.h"

//  TCR_EL1.T1SZ is 25 (TCREL1VAL in mmu.S): TTBR1_EL1 translates the top
//      2^(64-25) = 512GB of VA space, 0xFFFFFF80_00000000 upward.  The kernel is a
//      LINEAR map there -- kernel VA = physical + KERNEL_VA_BASE -- so converting is
//      an addition, never a lookup.
//
//  KERNEL_VA_BASE is 512GB-aligned.  The L1 index of a kernel virtual address
//      equals the L1 index of its physical address, so every identity-map table
//      this OS builds is ALSO a valid TTBR1 linear map, unchanged.

constexpr uint64_t KERNEL_VA_BASE = S_KERNEL_VA_BASE;

//  User address space (per task, TTBR0, T0SZ=25).
//
//  The window sits at 256GB (L1 index 256).  A task's L1 starts all zero, so nothing
//      requires it to sit that high; moving it lower is possible, but the tests
//      encode the address.  The geometry is part of the user ABI, so its values are set in
//      uapi/user_address_space.h; these are the kernel's names for them.

constexpr uint64_t USER_SPACE_BASE = S_USER_SPACE_BASE;                                                             //  256GB, L1 index 256

//  The window is 64GB: it SPANS L1 SLOTS 256..319 ([256GB, 320GB)).  It is a virtual budget
//      for everything the task can address; with demand paging, untouched VA costs nothing.
//      Anything up to slot 511 (a 256GB window) needs only a new S_USER_SPACE_SIZE.

constexpr uint64_t USER_SPACE_L1_INDEX_START = USER_SPACE_BASE >> 30;                                               //  256
constexpr uint64_t USER_SPACE_TOP            = S_USER_SPACE_TOP;                                                    //  base + 64GB = 320GB
constexpr uint64_t USER_SPACE_L1_INDEX_END   = (USER_SPACE_TOP - 1) >> 30;                                          //  319

//  Regions, low to high.  image is fixed (the flat binary links here); heap grows UP to
//      heap_top; the framebuffer's window is above it; the guard gap is never mapped (a wild pointer faults instead of clobbering);
//      the stack grows DOWN from stack_top.

constexpr uint64_t USER_IMAGE_BASE   = S_USER_IMAGE_BASE;                                                           //  +4MB    header+text RO+X, then data+bss RW+XN
constexpr uint64_t USER_START_BASE   = S_USER_START_BASE;                                                           //  +190MB  start information, one page, RO+XN
constexpr uint64_t USER_DEVICE_BASE  = S_USER_DEVICE_BASE;                                                          //  +192MB  device windows, Device-nGnRE
constexpr uint64_t USER_DEVICE_TOP   = S_USER_DEVICE_TOP;
constexpr uint64_t USER_DEVICE_SLOT  = S_USER_DEVICE_SLOT;
constexpr uint64_t USER_CHANNEL_BASE = S_USER_CHANNEL_BASE;                                                         //  +224MB  channel memory
constexpr uint64_t USER_CHANNEL_TOP  = S_USER_CHANNEL_TOP;
constexpr uint64_t USER_CHANNEL_SLOT = S_USER_CHANNEL_SLOT;
constexpr uint64_t USER_HEAP_BASE    = S_USER_HEAP_BASE;                                                            //  +256MB  RW+XN, grows up
constexpr uint64_t USER_UNSIGNED_HEAP_SIZE = S_USER_UNSIGNED_HEAP_SIZE;                                            //  the most an unsigned program gets of it
constexpr uint64_t USER_STACK_TOP    = S_USER_STACK_TOP;                                                            //  top of window
constexpr uint64_t USER_STACK_BOTTOM = S_USER_STACK_BOTTOM;                                                         //  stack grows down to here
constexpr uint64_t USER_UNSIGNED_STACK_BOTTOM = S_USER_STACK_TOP - S_USER_UNSIGNED_STACK_SIZE;                      //  an unsigned program's only to here
constexpr uint64_t USER_GUARD_BOTTOM = S_USER_GUARD_BOTTOM;                                                         //  [guard_bottom, stack_bottom) unmapped
constexpr uint64_t USER_HEAP_TOP     = S_USER_HEAP_TOP;                                                             //  exclusive heap ceiling
constexpr uint64_t USER_FRAMEBUFFER_BASE = S_USER_FRAMEBUFFER_BASE;                                                 //  Normal non-cacheable, up to the guard
constexpr uint64_t USER_FRAMEBUFFER_SIZE = S_USER_FRAMEBUFFER_SIZE;

static_assert(USER_IMAGE_BASE < USER_START_BASE,       "image must sit below the start information");
static_assert(USER_START_BASE + BYTES_4K <= USER_DEVICE_BASE, "start information must sit below the device windows");
static_assert(USER_DEVICE_TOP <= USER_CHANNEL_BASE,    "device windows must sit below the channel memory");
static_assert(USER_CHANNEL_TOP <= USER_HEAP_BASE,      "channel memory must sit below the heap");
static_assert((USER_CHANNEL_BASE % USER_CHANNEL_SLOT) == 0, "channel slots must be slot-aligned");
static_assert((USER_DEVICE_BASE % USER_DEVICE_SLOT) == 0, "device slots must be slot-aligned");
static_assert(USER_HEAP_BASE < USER_HEAP_TOP,          "heap region must be non-empty");
static_assert(USER_HEAP_BASE + USER_UNSIGNED_HEAP_SIZE <= USER_HEAP_TOP, "an unsigned program's heap must fit the heap region");
static_assert(USER_HEAP_TOP == USER_FRAMEBUFFER_BASE,  "heap ceiling abuts the framebuffer's window");
static_assert(USER_FRAMEBUFFER_BASE + USER_FRAMEBUFFER_SIZE == USER_GUARD_BOTTOM, "the framebuffer's window abuts the guard");
static_assert(USER_GUARD_BOTTOM < USER_STACK_BOTTOM,   "guard gap must be non-empty");
static_assert(USER_STACK_BOTTOM < USER_STACK_TOP,      "stack region must be non-empty");
static_assert((USER_UNSIGNED_STACK_BOTTOM >= USER_STACK_BOTTOM) && (USER_UNSIGNED_STACK_BOTTOM < USER_STACK_TOP), "an unsigned program's stack must fit the stack region");
static_assert((USER_SPACE_BASE & (BYTES_1G - 1)) == 0, "user window base must be 1GB-aligned");
static_assert(USER_SPACE_TOP <= (1ULL << 39),          "user window must fit the T0SZ=25 512GB TTBR0 range");
static_assert(USER_SPACE_L1_INDEX_END >= USER_SPACE_L1_INDEX_START, "L1 slot range sanity");
static_assert(USER_SPACE_L1_INDEX_END < 512,           "window must end inside the 512-entry L1");

constexpr uint64_t PhysicalToKernelVirtualAddress(uint64_t physical_address) { return physical_address + KERNEL_VA_BASE; }
constexpr uint64_t KernelVirtualAddressToPhysical(uint64_t virtual_address)  { return virtual_address - KERNEL_VA_BASE; }
