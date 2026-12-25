// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//	This assembly code borrows pretty heavily from Sergey Matyukevich's code in his rapsberry-pi-os github repository.
//		I am including his license below.  Without his code as a guide, it would have taken me much longer to get this working.

/*
MIT License

Copyright (c) 2018 Sergey Matyukevich

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

#include "os_config.h"
#include "sysregs.h"
#include "task/system_calls.h"
#include "enable_disable_irqs.h"


#define SYNC_INVALID_EL1t		0 
#define IRQ_INVALID_EL1t		1 
#define FIQ_INVALID_EL1t		2 
#define ERROR_INVALID_EL1t		3 

#define SYNC_INVALID_EL1h		4 
#define IRQ_INVALID_EL1h		5 
#define FIQ_INVALID_EL1h		6 
#define ERROR_INVALID_EL1h		7 

#define SYNC_INVALID_EL0_64	    8 
#define IRQ_INVALID_EL0_64	   	9 
#define FIQ_INVALID_EL0_64		10 
#define ERROR_INVALID_EL0_64	11 

#define SYNC_INVALID_EL0_32		12 
#define IRQ_INVALID_EL0_32		13 
#define FIQ_INVALID_EL0_32		14 
#define ERROR_INVALID_EL0_32	15 

#define SYNC_ERROR				16 
#define SYSCALL_ERROR			17 


//
//  Pretty simple IRQ kernel entry and exit routines below.  On entry, save all the registers on the stack.
//      On exit, restore the registers and execute the exception return.
//
//  The entry and exit routines optimize performance by reserving a block on the stack and then writing 
//      the CPU registers into that block in pairs (rather than push and pop).  Still we are saving a
//      bunch of registers, this is not super-lightweight....
//

#define EL0						0
#define EL1						1

.macro	KernelEntry, el
	clrex									//  Clear exclusive access monitor for exclusive load/store instructions

    sub	sp, sp, #S_FULL_CPU_STATE_FRAME_SIZE
    stp	x0, x1, [sp, #16 * 0]
    stp	x2, x3, [sp, #16 * 1]
    stp	x4, x5, [sp, #16 * 2]
    stp	x6, x7, [sp, #16 * 3]
    stp	x8, x9, [sp, #16 * 4]
    stp	x10, x11, [sp, #16 * 5]
    stp	x12, x13, [sp, #16 * 6]
    stp	x14, x15, [sp, #16 * 7]
    stp	x16, x17, [sp, #16 * 8]
    stp	x18, x19, [sp, #16 * 9]
    stp	x20, x21, [sp, #16 * 10]
    stp	x22, x23, [sp, #16 * 11]
    stp	x24, x25, [sp, #16 * 12]
    stp	x26, x27, [sp, #16 * 13]
    stp	x28, x29, [sp, #16 * 14]

	.if	\el == EL0
	mrs	x21, sp_el0
	.else
	add	x21, sp, #S_FULL_CPU_STATE_FRAME_SIZE
	.endif 

	mrs	x22, elr_el1    					//  For preemptive multi-tasking, save the ELR_EL1 and SPSR_EL1 registers as we can context switch in an IRQ Handler
	mrs	x23, spsr_el1

	stp	x30, x21, [sp, #16 * 15] 			//  Register 30 and the EL0 stack pointer
	stp	x22, x23, [sp, #16 * 16]			//  Program counter (more precisely, the EL1 link register) and pState (the EL1 Saved Program Status Register)

	mrs x22, tpidrro_el0
	mrs x23, tpidr_el1
	stp	x22, x23, [sp, #16 * 17]			//  The EL0 and EL1 thread pointers

	//  All of FP/SIMD: any kernel code, an interrupt handler included, may use it

	add	x21, sp, #S_FP_SIMD_FRAME_OFFSET
	stp	q0, q1, [x21, #16 * 0]
	stp	q2, q3, [x21, #16 * 2]
	stp	q4, q5, [x21, #16 * 4]
	stp	q6, q7, [x21, #16 * 6]
	stp	q8, q9, [x21, #16 * 8]
	stp	q10, q11, [x21, #16 * 10]
	stp	q12, q13, [x21, #16 * 12]
	stp	q14, q15, [x21, #16 * 14]
	stp	q16, q17, [x21, #16 * 16]
	stp	q18, q19, [x21, #16 * 18]
	stp	q20, q21, [x21, #16 * 20]
	stp	q22, q23, [x21, #16 * 22]
	stp	q24, q25, [x21, #16 * 24]
	stp	q26, q27, [x21, #16 * 26]
	stp	q28, q29, [x21, #16 * 28]
	stp	q30, q31, [x21, #16 * 30]
	mrs	x22, fpcr
	mrs	x23, fpsr
	add	x21, x21, #16 * 32
	stp	x22, x23, [x21]
	cbz	x22, 77f
	msr	fpcr, xzr							//  What was interrupted may have chosen a rounding mode: the kernel runs on the default
77:
.endm

.macro	KernelExit, el
	DisableIRQs								//  Disable IRQs - we do not want to be interrupted during the context switch

	add	x21, sp, #S_FP_SIMD_FRAME_OFFSET
	ldp	q0, q1, [x21, #16 * 0]
	ldp	q2, q3, [x21, #16 * 2]
	ldp	q4, q5, [x21, #16 * 4]
	ldp	q6, q7, [x21, #16 * 6]
	ldp	q8, q9, [x21, #16 * 8]
	ldp	q10, q11, [x21, #16 * 10]
	ldp	q12, q13, [x21, #16 * 12]
	ldp	q14, q15, [x21, #16 * 14]
	ldp	q16, q17, [x21, #16 * 16]
	ldp	q18, q19, [x21, #16 * 18]
	ldp	q20, q21, [x21, #16 * 20]
	ldp	q22, q23, [x21, #16 * 22]
	ldp	q24, q25, [x21, #16 * 24]
	ldp	q26, q27, [x21, #16 * 26]
	ldp	q28, q29, [x21, #16 * 28]
	ldp	q30, q31, [x21, #16 * 30]
	add	x21, x21, #16 * 32
	ldp	x22, x23, [x21]
	mrs	x21, fpcr
	cmp	x21, x22
	b.eq	78f									//  Writing FPCR can be self-synchronizing, so only when it changes
	msr	fpcr, x22
78:
	msr	fpsr, x23

	ldp	x22, x23, [sp, #16 * 17]
	msr	tpidrro_el0, x22
	msr	tpidr_el1, x23

	ldp	x22, x23, [sp, #16 * 16]
	ldp	x30, x21, [sp, #16 * 15] 

	.if	\el == EL0
	msr	sp_el0, x21
	.endif 

	msr	elr_el1, x22						//  Restore the ELR_EL1 and SPSR_EL1 registers
	msr	spsr_el1, x23

    ldp	x0, x1, [sp, #16 * 0]
    ldp	x2, x3, [sp, #16 * 1]
    ldp	x4, x5, [sp, #16 * 2]
    ldp	x6, x7, [sp, #16 * 3]
    ldp	x8, x9, [sp, #16 * 4]
    ldp	x10, x11, [sp, #16 * 5]
    ldp	x12, x13, [sp, #16 * 6]
    ldp	x14, x15, [sp, #16 * 7]
    ldp	x16, x17, [sp, #16 * 8]
    ldp	x18, x19, [sp, #16 * 9]
    ldp	x20, x21, [sp, #16 * 10]
    ldp	x22, x23, [sp, #16 * 11]
    ldp	x24, x25, [sp, #16 * 12]
    ldp	x26, x27, [sp, #16 * 13]
    ldp	x28, x29, [sp, #16 * 14]
    add	sp, sp, #S_FULL_CPU_STATE_FRAME_SIZE
    eret												//  eret restores the PSTATE which will re-enable IRQs
.endm


.macro HandleInvalidEntry el, type
    KernelEntry \el

    //  Setup the call to show the invalid entry message

    mov	x0, #\type
    mrs	x1, esr_el1
    mrs	x2, elr_el1
    mrs	x3, far_el1
    bl	ShowInvalidExceptionTableEntryMessage
    
    //  Just park the core, no recovery possible

    b ParkCore
.endm

//  Variant for paths where KernelEntry has already run -- avoids pushing a second frame.
.macro HandleInvalidEntryNoFrame el, type
    mov	x0, #\type
    mrs	x1, esr_el1
    mrs	x2, elr_el1
    mrs	x3, far_el1
    bl	ShowInvalidExceptionTableEntryMessage
    b ParkCore
.endm

//
//  Macro to define an exception vector table entry.  Interrupts are a subset of Exceptions in AARCH64. 
//      
//  Each vector table entry may be a maximum of 128 bytes (0x80) so the alignment for each
//      table entry is specified as 7 which results in 2^7 or 128 bytes per table entry.
//      
//  Each entry simply takes a label and places a 'branch to' label instruction into the table.
//

.macro	ExceptionVectorTableEntry	label
    .align	7
    b	\label
.endm

//	Define a table of exception vectors.  This table is used to dispatch exceptions to the appropriate handler.

.align	11
.globl __exception_vectors
__exception_vectors:

    //  This first set of four entries is for exceptions raised when execution is at EL1 and the SPSel register holds 0.
    //      When SPSel = 0, the stack pointer (SP) is shared between EL1 and EL0. 

	ExceptionVectorTableEntry	sync_invalid_el1t			// Synchronous EL1t
	ExceptionVectorTableEntry	irq_invalid_el1t            // IRQ EL1t
	ExceptionVectorTableEntry	fiq_invalid_el1t			// FIQ EL1t
	ExceptionVectorTableEntry	error_invalid_el1t			// Error EL1t

    //  This second set of four entries is for exceptions raised when execution is at EL1 and the SPSel register holds 1.
    //      When SPSel = 1, there are separate stack pointers (SP) for EL1 and EL0 (and EL2 and EL3 also).

	ExceptionVectorTableEntry	EL1_SynchronousException	// Synchronous EL1h
	ExceptionVectorTableEntry	EL1_IRQ		                // IRQ EL1h
	ExceptionVectorTableEntry	fiq_invalid_el1h			// FIQ EL1h
	ExceptionVectorTableEntry	error_invalid_el1h			// Error EL1h

    //  This first set of four entries is for exceptions raised when execution is at EL0 and the core is executing 64 bit code

	ExceptionVectorTableEntry	EL0_SynchronousException	// Synchronous 64-bit EL0
	ExceptionVectorTableEntry	EL0_IRQ						// IRQ 64-bit EL0
	ExceptionVectorTableEntry	fiq_invalid_el0_64			// FIQ 64-bit EL0
	ExceptionVectorTableEntry	error_invalid_el0_64		// Error 64-bit EL0

    //  This first set of four entries is for exceptions raised when execution is at EL0 and the core is executing 32 bit code

	ExceptionVectorTableEntry	sync_invalid_el0_32			// Synchronous 32-bit EL0
	ExceptionVectorTableEntry	irq_invalid_el0_32			// IRQ 32-bit EL0
	ExceptionVectorTableEntry	fiq_invalid_el0_32			// FIQ 32-bit EL0
	ExceptionVectorTableEntry	error_invalid_el0_32		// Error 32-bit EL0

//
//  Branch symbols for the exception vector table entries
//      Error conditions are fully enumerated.
//

sync_invalid_el1t:
	HandleInvalidEntry EL1, SYNC_INVALID_EL1t

irq_invalid_el1t:
	HandleInvalidEntry EL1, IRQ_INVALID_EL1t

fiq_invalid_el1t:
	HandleInvalidEntry EL1, FIQ_INVALID_EL1t

error_invalid_el1t:
	HandleInvalidEntry EL1, ERROR_INVALID_EL1t

sync_invalid_el1h:
	HandleInvalidEntry EL1, SYNC_INVALID_EL1h

irq_invalid_el1h:
	HandleInvalidEntry EL1, IRQ_INVALID_EL1h

fiq_invalid_el1h:
	HandleInvalidEntry EL1, FIQ_INVALID_EL1h

error_invalid_el1h:
	HandleInvalidEntry EL1, ERROR_INVALID_EL1h

sync_invalid_el0_64:
	HandleInvalidEntry EL0, SYNC_INVALID_EL0_64

irq_invalid_el0_64:
	HandleInvalidEntry EL0, IRQ_INVALID_EL0_64

fiq_invalid_el0_64:
	HandleInvalidEntry EL0, FIQ_INVALID_EL0_64

error_invalid_el0_64:
	HandleInvalidEntry EL0, ERROR_INVALID_EL0_64

sync_invalid_el0_32:
	HandleInvalidEntry EL0, SYNC_INVALID_EL0_32

irq_invalid_el0_32:
	HandleInvalidEntry EL0, IRQ_INVALID_EL0_32

fiq_invalid_el0_32:
	HandleInvalidEntry EL0, FIQ_INVALID_EL0_32

error_invalid_el0_32:
	HandleInvalidEntry EL0, ERROR_INVALID_EL0_32


//
//	Interrupt handlers for EL1 and EL0.  These are the entry points for IRQs and FIQs.
//

EL1_IRQ:
	KernelEntry EL1
	bl	HandleIRQ
	KernelExit EL1


EL0_IRQ:
	KernelEntry EL0 
	bl	HandleIRQ
	bl	ReturningToUserSpace								//	exits the task instead if it is being killed
	KernelExit EL0 

//
//	Setup Synchronous Exception handling for both EL0 and EL1.  This will allow us to make system calls
//		from withing kernel mode (EL1) as well as from user mode (EL0).  The advantage of this is that tasks
//		can be written with sys calls and be moved seamlessly between Kernal or User mode.
//

exception_syndrome	.req	x25									//	syndrome register aliased to register 25
num_system_calls	.req	x26									//	number of system calls aliased to register 25
syscall_number		.req	x27									//	syscall number aliased to register 26
syscall_table_ptr	.req	x28									//	syscall table pointer aliased to register 27

//	EL1 synchronous exception handler

EL1_SynchronousException:
	KernelEntry EL1
	mrs		exception_syndrome, esr_el1							//	Read the syndrome register
	lsr		x24, exception_syndrome, #ESR_ELx_EC_SHIFT			//	Shift right to get Exception class in lower 6 bits
	and		x24, x24, #0x3F										//	Isolate the exception class - there is another field in the register if FEAT_LS64 is implemented
	cmp		x24, #ESR_ELx_EC_SVC64								//	If the exception is from SVC in 64-bit state, then
	b.eq	EL1_SyscallDispatcher								//		branch to the syscall dispatcher
	cmp		x24, #ESR_ELx_EC_DABT_CUR						//	Check for an abort at EL1 (probe fault)
	b.eq	EL1_ProbeFault
	cmp		x24, #ESR_ELx_EC_IABT_CUR
	b.ne	EL1_SynchronousFault
EL1_ProbeFault:
	adrp	x0, __device_probe_in_progress
	ldr		w1, [x0, :lo12:__device_probe_in_progress]
	cbz		w1, EL1_SynchronousFault						//	not probing - treat as real fault
	str		wzr, [x0, :lo12:__device_probe_in_progress]
	adrp	x0, __device_probe_faulted
	mov		w1, #1
	str		w1, [x0, :lo12:__device_probe_faulted]
	ldr		x0, [sp, #16 * 15]								//	a probed call returns to its caller
	cmp		x24, #ESR_ELx_EC_IABT_CUR
	b.eq	EL1_ProbeResume
	ldr		x0, [sp, #16 * 16]								//	step ELR_EL1 past the faulting load or store
	add		x0, x0, #4
EL1_ProbeResume:
	str		x0, [sp, #16 * 16]
	KernelExit EL1
EL1_SynchronousFault:
	HandleInvalidEntryNoFrame EL1, SYNC_ERROR

EL1_SyscallDispatcher:
	adrp	syscall_table_ptr, __system_call_table				//	load syscall table pointer: .rodata is beyond adr's 1 MB
	add		syscall_table_ptr, syscall_table_ptr, :lo12:__system_call_table
	uxtw	syscall_number, w8									//	syscall number in w8
	mov		num_system_calls, #NUMBER_OF_SYSTEM_CALLS
	cmp     syscall_number, num_system_calls        			//	check upper syscall limit
	b.hs	EL1_SyscallIndexOutOfRange

	add		x16, syscall_table_ptr, syscall_number, lsl #S_SYSTEM_CALL_ENTRY_SHIFT
	ldr		x16, [x16]											//	the entry's handler
	blr		x16													//	call system_call routine
	str		x0, [sp, 0]											//  Returned x0 - zero is offset of x0 in the stack frame
	KernelExit EL1


EL1_SyscallIndexOutOfRange:

	//	An EL1 syscall index out of range is a Kernel error - kill the OS.

	HandleInvalidEntryNoFrame EL1, SYSCALL_ERROR

//	EL0 synchronous exception handler

EL0_SynchronousException:
	KernelEntry EL0
	mrs		exception_syndrome, esr_el1							//	Read the syndrome register
	lsr		x24, exception_syndrome, #ESR_ELx_EC_SHIFT			//	Shift right to get Exception class
	and		x24, x24, #0x3F										//	Isolate the exception class - there is another field in the register if FEAT_LS64 is implemented
	cmp		x24, #ESR_ELx_EC_SVC64								//	If the exception is from SVC in 64-bit state, then
	b.eq	EL0_SyscallDispatcher								//		branch to the syscall dispatcher

	//	Not a syscall.  Before treating it as fatal, try demand paging: an unmapped heap or
	//		stack page is a normal, recoverable event.  The C handler returns 1 only when it
	//		has mapped the page; then KernelExit EL0 restores the full CPU state (including the
	//		faulting PC saved in the frame's ELR slot) and eret re-runs the faulting instruction,
	//		which now succeeds.
	//		It returns 0 for anything else and we fall through to the kill-the-task path.
	//
	//	ESR/ELR/FAR are kept in x19-x21 so they survive the C call for the kill path.  These
	//		are callee-saved, and KernelEntry EL0 already saved the user's values to the frame
	//		that KernelExit EL0 restores, so using them here is free.

	mrs		x19, esr_el1
	mrs		x20, elr_el1
	mrs		x21, far_el1

	mov		x0, x19
	mov		x1, x20
	mov		x2, x21
	bl		HandleDemandPageFault
	cbz		w0, EL0_UserFault									//	int return: only w0 is defined (AAPCS64)

	bl		ReturningToUserSpace
	KernelExit EL0												//	page faulted in: retry the instruction

EL0_UserFault:

	//	A genuine fault taken at EL0.  Kill the TASK, not the core: an EL1 fault is fatal,
	//		but a user program faulting is an ordinary event.  The frame KernelEntry EL0 built
	//		is the SAME frame a syscall runs on, which is why HandleUserTaskFault can simply
	//		call Exit() the way sc_Exit does.  HandleUserTaskFault never returns.

	mov		x0, x19
	mov		x1, x20
	mov		x2, x21
	bl		HandleUserTaskFault

	HandleInvalidEntryNoFrame EL0, SYNC_ERROR								//	unreachable -- Exit() does not return

EL0_SyscallDispatcher:

	adrp	syscall_table_ptr, __system_call_table				//	load syscall table pointer: .rodata is beyond adr's 1 MB
	add		syscall_table_ptr, syscall_table_ptr, :lo12:__system_call_table
	uxtw	syscall_number, w8									//	syscall number in w8
	mov		num_system_calls, #NUMBER_OF_SYSTEM_CALLS
	cmp     syscall_number, num_system_calls        			//	check upper syscall limit
	b.hs	EL0_SyscallIndexOutOfRange

	add		x16, syscall_table_ptr, syscall_number, lsl #S_SYSTEM_CALL_ENTRY_SHIFT
	ldp		x16, x17, [x16]										//	the entry's handler, and whether EL0 may call it
	cbz		x17, EL0_SyscallNotPermitted
	blr		x16													//	call system_call routine

EL0_SyscallReturn:
	str		x0, [sp, 0]											// 	Returned x0 - zero is offset of x0 in the stack frame
	bl		ReturningToUserSpace
	KernelExit EL0

EL0_SyscallNotPermitted:
	mov		x0, #SYS_NOT_PERMITTED
	b		EL0_SyscallReturn

EL0_SyscallIndexOutOfRange:

	//	An out-of-range syscall number is a user program error, not a kernel fault - kill the task

	mrs		x0, esr_el1
	mrs		x1, elr_el1
	mrs		x2, far_el1
	bl		HandleUserTaskFault

	HandleInvalidEntryNoFrame EL0, SYSCALL_ERROR							//	unreachable -- Exit() does not return

//
//	ReturnFromForkASMStub is called from the C 'TaskManager::ReturnFromFork()' function when new processes or threads are created.
//	

.globl ReturnFromForkASMStub
ReturnFromForkASMStub:
	cbz	x19, ReturnToUserSpace									//	If x19 is zero, return to EL0 which is user space
	mov	x0, x20
	blr	x19

ReturnToUserSpace:
	bl	ReturningToUserSpace

	//	Reload SP with this task's initial CPU-state frame before KernelExit pops it.
	//
	//	We are several call frames deep here -- TaskManagerImpl::ReturnFromFork() called
	//		this stub, and a wrapper that RETURNS (only a user task's does) pushed its own
	//		frame on top -- so the current SP is nowhere near the frame KernelExit EL0 has
	//		to restore from.  This never mattered before user tasks existed: every kernel
	//		wrapper ends in Exit(), which never returns, so this code was unreachable.

	bl	GetTaskInitialCPUStateFrame
	mov	sp, x0

	DisableIRQs													//	Disable IRQs				
	KernelExit EL0
