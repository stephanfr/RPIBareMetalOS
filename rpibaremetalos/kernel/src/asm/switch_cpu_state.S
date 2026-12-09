// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//
//	This method assumes there are pointers to Task::CPUState instance in x0 and x1.
//		The current state gets saved in the instance pointed to by x0 and the state pointed
//		to by x1 gets restored to the CPU.
//
//	Not everything in the CPU is saved, just a subset of registers.  These registers are
//		are guaranteed to be unmodified following a function call.  Since task switching occurs
//		as a result of a call to 'schedule', the other registers are assumed by the compiler to
//		be volatile.
//
//	Call with IRQs disabled.  They stay disabled: the switched-in task resumes with the mask its switch out
//		left it, so code after a switch runs under the same mask as the code before it.  A new task's first
//		code, ReturnFromFork, enables them itself.

.globl SwitchCPUState
SwitchCPUState:
	clrex								// Clear exclusive access monitor for exclusive load/store

	mov	x9, sp
	stp	x19, x20, [x0], #16
	stp	x21, x22, [x0], #16
	stp	x23, x24, [x0], #16
	stp	x25, x26, [x0], #16
	stp	x27, x28, [x0], #16
	stp	x29, x9, [x0], #16
	str	x30, [x0], #8
	mrs x2, tpidrro_el0
	mrs x3, tpidr_el1
	stp x2, x3, [x0], #16
	stp	d8, d9, [x0], #16
	stp	d10, d11, [x0], #16
	stp	d12, d13, [x0], #16
	stp	d14, d15, [x0], #16
	mrs	x2, fpcr
	mrs	x3, fpsr
	stp	x2, x3, [x0]

	ldp	x19, x20, [x1], #16
	ldp	x21, x22, [x1], #16
	ldp	x23, x24, [x1], #16
	ldp	x25, x26, [x1], #16
	ldp	x27, x28, [x1], #16
	ldp	x29, x9, [x1], #16
	ldr	x30, [x1], #8
	ldp x2, x3, [x1], #16
	msr tpidrro_el0, x2
	msr tpidr_el1, x3
	ldp	d8, d9, [x1], #16
	ldp	d10, d11, [x1], #16
	ldp	d12, d13, [x1], #16
	ldp	d14, d15, [x1], #16
	ldp	x2, x3, [x1]
	mrs	x4, fpcr
	cmp	x4, x2
	b.eq	1f							// Writing FPCR can be self-synchronizing, so only when it changes
	msr	fpcr, x2
1:
	msr	fpsr, x3
	mov	sp, x9
	ret
