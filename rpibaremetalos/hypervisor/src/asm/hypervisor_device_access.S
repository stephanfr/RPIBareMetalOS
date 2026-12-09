// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The device loads and stores EL2 makes for VM 1, which a device can fault (its clock off, a PCIe link down).  A
//      data abort on an instruction between __hyp_device_access_start and __hyp_device_access_end resumes at
//      HypDeviceAccessFaulted (HypervisorHandleSyncCurrent), which puts back the ELR_EL2 and SPSR_EL2 of the exception
//      being handled and returns 1.
//
//  uint32_t HypDeviceLoad(uint64_t address, uint32_t size, uint64_t *value)
//  uint32_t HypDeviceStore(uint64_t address, uint32_t size, uint64_t value)
//  uint32_t HypDeviceReadBlock(uint64_t port, uint64_t buffer, uint64_t words)
//  uint32_t HypDeviceWriteBlock(uint64_t port, uint64_t buffer, uint64_t words)
//
//  x4 and x5 hold ELR_EL2 and SPSR_EL2 across the access: the nested exception restores every register it saved.
//
//  The block loops make one 32-bit access to the port per word and keep the words in registers.  The kernel's buffer
//      is Device memory to EL2 too, so every access to it is a bus transaction: they move it 16 bytes at a time
//      once it is 8-byte aligned.  A buffer access in the range would also be taken for a device fault, but the
//      buffer is RAM that HypervisorTransferCheck has checked.

.section ".text", "ax", %progbits

.globl HypDeviceLoad
HypDeviceLoad:
    mrs     x4, elr_el2
    mrs     x5, spsr_el2
    cmp     w1, #1
    b.eq    .Lload8
    cmp     w1, #2
    b.eq    .Lload16
    cmp     w1, #4
    b.eq    .Lload32
    b       .Lload64

.globl HypDeviceStore
HypDeviceStore:
    mrs     x4, elr_el2
    mrs     x5, spsr_el2
    cmp     w1, #1
    b.eq    .Lstore8
    cmp     w1, #2
    b.eq    .Lstore16
    cmp     w1, #4
    b.eq    .Lstore32
    b       .Lstore64

.globl HypDeviceReadBlock
HypDeviceReadBlock:
    mrs     x4, elr_el2
    mrs     x5, spsr_el2
    b       .Lread_block

.globl HypDeviceWriteBlock
HypDeviceWriteBlock:
    mrs     x4, elr_el2
    mrs     x5, spsr_el2
    b       .Lwrite_block

.globl __hyp_device_access_start
__hyp_device_access_start:

.Lread_block:
    cbz     x2, .Ldone
    tbz     x1, #2, .Lread_fours
    ldr     w3, [x0]
    str     w3, [x1], #4
    sub     x2, x2, #1
.Lread_fours:
    cmp     x2, #4
    b.lo    .Lread_ones
    ldr     w3, [x0]
    ldr     w6, [x0]
    ldr     w7, [x0]
    ldr     w8, [x0]
    bfi     x3, x6, #32, #32
    bfi     x7, x8, #32, #32
    stp     x3, x7, [x1], #16
    sub     x2, x2, #4
    b       .Lread_fours
.Lread_ones:
    cbz     x2, .Ldone
    ldr     w3, [x0]
    str     w3, [x1], #4
    sub     x2, x2, #1
    b       .Lread_ones

.Lwrite_block:
    cbz     x2, .Ldone
    tbz     x1, #2, .Lwrite_fours
    ldr     w3, [x1], #4
    str     w3, [x0]
    sub     x2, x2, #1
.Lwrite_fours:
    cmp     x2, #4
    b.lo    .Lwrite_ones
    ldp     x3, x7, [x1], #16
    str     w3, [x0]
    lsr     x3, x3, #32
    str     w3, [x0]
    str     w7, [x0]
    lsr     x7, x7, #32
    str     w7, [x0]
    sub     x2, x2, #4
    b       .Lwrite_fours
.Lwrite_ones:
    cbz     x2, .Ldone
    ldr     w3, [x1], #4
    str     w3, [x0]
    sub     x2, x2, #1
    b       .Lwrite_ones

.Lload8:
    ldrb    w3, [x0]
    b       .Lloaded
.Lload16:
    ldrh    w3, [x0]
    b       .Lloaded
.Lload32:
    ldr     w3, [x0]
    b       .Lloaded
.Lload64:
    ldr     x3, [x0]
    b       .Lloaded

.Lstore8:
    strb    w2, [x0]
    b       .Ldone
.Lstore16:
    strh    w2, [x0]
    b       .Ldone
.Lstore32:
    str     w2, [x0]
    b       .Ldone
.Lstore64:
    str     x2, [x0]
    b       .Ldone

.globl __hyp_device_access_end
__hyp_device_access_end:

.Lloaded:
    str     x3, [x2]
.Ldone:
    mov     w0, #0
    ret

.globl HypDeviceAccessFaulted
HypDeviceAccessFaulted:
    msr     elr_el2, x4
    msr     spsr_el2, x5
    mov     w0, #1
    ret
