// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpu_part_nums.h"
#include "processor_cores.h"
#include "os_memory_config.h"
#include "enable_disable_irqs.h"
#include "hypervisor_config.h"
#include "kernel_image_config.h"
#include "signed_image.h"

#define BIT(x) (1 << (x))

#define ACTLR_VAL           (BIT(0) | BIT(1) | BIT(4) | BIT(5) | BIT(6))

#define CPUECTLR_EL1		S3_1_C15_C2_1
#define CPUECTLR_EL1_SMPEN	BIT(6)

#define L2CTLR_EL1		    S3_1_C11_C0_2

#define SPSR_EL3_D		    BIT(9)
#define SPSR_EL3_A		    BIT(8)
#define SPSR_EL3_I		    BIT(7)
#define SPSR_EL3_F		    BIT(6)
#define SPSR_EL3_MODE_EL2H	9
#define SPSR_EL3_VAL        (SPSR_EL3_D | SPSR_EL3_A | SPSR_EL3_I | SPSR_EL3_F | SPSR_EL3_MODE_EL2H)

#define SPSR_EL2_MASK_ALL 	(7 << 6)
#define SPSR_EL2_EL1h		(5 << 0)
#define SPSR_EL2_VALUE		(SPSR_EL2_MASK_ALL | SPSR_EL2_EL1h)


//  Register usage:
//  x0  - return value from function calls and local scratchpad register
//  x9  - local scratchpad register
//  x10 - local scratchpad register
//  x11 - local scratchpad register
//  x12 - local scratchpad register
//  x13 - local scratchpad register
//  x14 - local scratchpad register
//  x15 - local scratchpad register used in macros to avoid tripping up state in the rest of the code
//  x19 - holds number of currently executing core
//  x20 - holds the board hardware id
//  x21 - holds the address of the core state table
//  x22 - holds the address of the core jump table
//  x23 - holds a flag to indicate if we arrived in EL3
//  x24 - holds the number of cores available
//  x25 - used for local variables that will not be changed by subroutine calls
//  x26 - used for local variables that will not be changed by subroutine calls
//  x28 - holds x0 as the firmware (or the supervisor) passed it: the device tree's physical address on core 0

.section ".text.boot"

.equ supervisor_el2_spin_table, 0xd8

//  Register aliases to make the code a bit more readable

x19_coreNumber .req x19
x20_boardHWId .req x20
x21_coreStateTableAddress .req x21
x22_coreJumpTableAddress .req x22
x23_arrivedInEL3 .req x23
x24_numberOfCoresAvailable .req x24
x28_firmwareDeviceTree .req x28


.macro InitializeLocalRegisterVariables
    bl      IdentifyBoardType
    mov     x20_boardHWId, x0
    mrs     x19_coreNumber, MPIDR_EL1

    //  Core index location depends on the CPU topology:
    //    A53 (RPi3) / A72 (RPi4): legacy layout, core index in Aff0 (bits 1:0).
    //    A76 (RPi5): DynamIQ, core index in Aff1 (bits 15:8); Aff0 is the thread.
    //  Extracting Aff0 on RPi5 yields 0 for every core, so secondary cores would
    //      all masquerade as core 0.

    cmp     x20_boardHWId, #RPI_BOARD_ENUM_RPI5
    b.eq    99f
    and     x19_coreNumber, x19_coreNumber, #3
    b       98f
99:
    ubfx    x19_coreNumber, x19_coreNumber, #8, #8
98:
    bl      DetermineNumberOfCores
    mov     x24_numberOfCoresAvailable, x0
    adrp    x21_coreStateTableAddress, __core_state
    add     x21_coreStateTableAddress, x21_coreStateTableAddress, :lo12:__core_state
    adrp    x22_coreJumpTableAddress, __core_jump_table
    add     x22_coreJumpTableAddress, x22_coreJumpTableAddress, :lo12:__core_jump_table
.endm

.macro	SetCoreState, new_state
    mov     w0, \new_state
    mov     x15, x21_coreStateTableAddress
    add     x15, x15, x19_coreNumber, lsl #2
    str     w0, [x15]
    dc 		civac, x15
.endm

.macro	GetCoreState, core_number
    mov     x0, \core_number
    mov     x15, x21_coreStateTableAddress
    add     x15, x15, x0, lsl #2
    dc 		civac, x15
    ldr     w0, [x15]
.endm

//  Saves the board HW type in a global variable.  Only works in EL1

.macro SaveBoardHWType
    adrp    x15, __hw_board_type
    add     x15, x15, :lo12:__hw_board_type
    str     x20_boardHWId, [x15]
.endm

//  Saves the device tree address the firmware passed.  Only works in EL1

.macro SaveFirmwareDeviceTree
    adrp    x15, __firmware_device_tree_address
    add     x15, x15, :lo12:__firmware_device_tree_address
    str     x28_firmwareDeviceTree, [x15]
.endm

//  Saves the number of cores available.  Only works in EL1

.macro SaveNumberOfCoresAvailable
    adrp    x15, __number_of_cores_available
    add     x15, x15, :lo12:__number_of_cores_available
    str     x24_numberOfCoresAvailable, [x15]
.endm

//  In the code below, be cautious about alignment for any points to which the code will jump.
//      There are align directives inline before key locations, but if the code is modified with more jump points
//      then additional align directives may be needed.  If this is tripped up, then the code will work fine when
//      the jump points align correctly but then crash when a new instruction is added that throws off alignment.
//  The code is also pretty run-on, I have added macros and a couple subroutines but mostly this is just linear
//      intialization code with various internal jump points.  I could break it up more but I doubt that would
//      improve readability or flow.
//  There is a state machine, albeit a very simple one.  Core 0 does most of the heavy lifting, including bringing
//      up the other cores.  Depending on the EL we enter, then either all secondary cores will arrive here in EL3
//      or they will be spinning in EL2 and have to be released using a low memory location specified by the SUPERVISOR
//      to provide a jump address, when core 0 is ready to release them. Cores released from the SUPERVISOR, or bypassing
//      from EL3, will flow seamlessly into stack configuration and drop down to EL1. They rendezvous by spinning in EL1
//      waiting for another jump address, this time most likely from a call to CoreExecute() in the C/C++ code.
//  Only Core 0 will make it to KernelMain, all other cores will spin in EL1 until they get a jump address to a different
//      void() function in the C code.  The first part of KernelMain is also one-time initialization code.
//  In general all cores get the same control register configuration, the only real difference is that core 0
//      initializes the C++ statics and bss space before moving the other cores to EL1 spin loops and going to KernelMain.
//  The kernel boot process uses a two-stage MMU strategy. First, an 'early MMU' setup is configured here in assembly
//      to provide a minimal viable identity-mapped environment. This allows C/C++ static initialization and basic
//      functionality to run safely. Later in the C++ kernel code, a 'full MMU' model is configured and enabled,
//      which supersedes the early MMU configuration. Because of this transition, there are memory barriers (dmb, isb)
//      placed throughout the initialization to ensure that the effects of MMU and cache state changes are visible
//      before execution continues.

.global _start

_start:

    b       boot_entry

    .org    _start + KERNEL_HDR_IMAGE_VERSION
    .word   KERNEL_IMAGE_VERSION
    .org    _start + KERNEL_HDR_SIGNED
    .fill   SIGNED_IMAGE_HEADER_SIZE, 1, 0                      //  crypto/tools/signing_tool.py fills this in
    .org    _start + KERNEL_HDR_SIZE

boot_entry:

    //  Before anything overwrites it.  The hypervisor install and every C function preserve x19-x29.

    mov     x28_firmwareDeviceTree, x0

    mov     x23_arrivedInEL3, #0

    //  Set move to EL1
    //
    //      This will require some config at EL3 and EL2, which is dependent on the EL level when we enter this code.
    //      The default armstub configures EL3 and then jumps to this code in EL2.
    //      The supervisor.bin with this project does not change the EL at all, so we will enter here at EL3.

    //  Determine if we are running at EL3 - this can occur if the default armstub is replaced

    mov     x23_arrivedInEL3, #0

    mrs     x9, CurrentEL
    and     x9, x9, #12                             // clear reserved bits

    cmp     x9, #12
    bne     running_in_el2                         //  Not running on EL3, so skip to EL2 entry point

    //  Running at EL3 

    InitializeLocalRegisterVariables

    //  Update the core state

    SetCoreState #CORE_STARTED_IN_EL3

    mov     x23_arrivedInEL3, #1                    //  Set flag to indicate we arrived in EL3

    //  L2CTLR_EL1 (S3_1_C11_C0_2) and CPUECTLR_EL1 (S3_1_C15_C2_1) below are the
    //      Cortex-A53/A72 IMPLEMENTATION DEFINED encodings.  The Cortex-A76 in the
    //      RPi5 implements NEITHER at those encodings -- it relocates CPUECTLR_EL1
    //      to S3_0_C15_C1_4 and has no L2CTLR_EL1 equivalent (confirmed against ARM
    //      Trusted Firmware's include/lib/cpus/aarch64/cortex_a{72,76}.h).  Executing
    //      them on an A76 raises an Undefined Instruction exception, and VBAR_EL3 is
    //      not set yet here -- so there is no vector to take it to and the core dies
    //      silently, before board detection, the MMU, or any console exists.
    //
    //      Neither is needed on the A76: SMPEN is an A53/A72 bit (A76 cache coherency
    //      is always on, which is why TF-A's own A76 reset handler never touches it),
    //      and the L2 latency setting is A72-specific tuning.

    cmp     x20_boardHWId, #RPI_BOARD_ENUM_RPI5
    b.eq    skip_a53_a72_imp_def_registers

	// Set L2 read/write cache latency to 3

	mrs     x9, L2CTLR_EL1
	mov     x10, #0x22
	orr     x9, x9, x10
	msr     L2CTLR_EL1, x9

skip_a53_a72_imp_def_registers:

	//  Set up ACTLR

	mov     x9, #ACTLR_VAL
	msr     ACTLR_EL3, x9

	//  Set SMPEN -- A53/A72 only, see the comment above

    cmp     x20_boardHWId, #RPI_BOARD_ENUM_RPI5
    b.eq    skip_smpen

	mov     x9, #CPUECTLR_EL1_SMPEN
	msr     CPUECTLR_EL1, x9

skip_smpen:

    //  Identify the board type and then setup the physical timer

    bl      IdentifyBoardType
    mov     x20_boardHWId, x0                                   //  Copy board type into register

    bl      SetupPhysicalTimer                                  //  Board HW id must be passed in x0

    //  RPi3 has no GIC-400, so skip it there.  RPi4 and RPi5 both configure it on
    //      every core: ConfigureGIC400 internally restricts the shared distributor
    //      setup to core 0 and lets each core enable its own (banked) CPU interface.
    //
    //  NOTE: x0 does NOT still hold the board type here -- SetupPhysicalTimer above
    //      returns its own status code in x0 -- so reload it from x20.

    cmp     x20_boardHWId, #RPI_BOARD_ENUM_RPI3
    b.eq    skip_gic_config

    mov     x0, x20_boardHWId
    bl      ConfigureGIC400

skip_gic_config:

    //  Set up SCTLR_EL2
	//      All set bits below are res1. LE, no WXN/I/SA/C/A/M
	//      The hypervisor sets its own value on install; this one makes the EL2 code before that (the
	//      hypervisor header check) run with a defined endianness and alignment-check setting.

	ldr     x9, =0x30c50830
	msr     SCTLR_EL2, x9
    
	//  Switch to EL2

	mov     x9, #SPSR_EL3_VAL
	msr     SPSR_EL3, x9
	adr     x9, running_in_el2
	msr     ELR_EL3, x9
	eret

    //  Running at EL2 - processor will be in EL2 on entry with the default armstub

.align 4
running_in_el2:

    //  Setup the local registers holding the core number, etc

    InitializeLocalRegisterVariables

    //  Update the core state

    GetCoreState x19_coreNumber
    cmp     w0, #CORE_STARTED_IN_EL3
    b.eq    skip_set_core_started_el2

    SetCoreState #CORE_STARTED_IN_EL2

skip_set_core_started_el2:

    SetCoreState #CORE_CONFIGURING_STACKS_IN_EL2

    //  Set up the stack locations for this core

    mov     x9, #EL1_CORE_INITIALIZATION_STACK_SIZE_IN_BYTES
    mov     x10, #EL0_CORE_INITIALIZATION_STACK_SIZE_IN_BYTES

    add     x11, x9, x10
    mul     x11, x11, x19_coreNumber

    adrp    x12, __per_core_initialization_stack_bottom
    add     x12, x12, :lo12:__per_core_initialization_stack_bottom
    add     x12, x12, x11
    add     x12, x12, x9
    msr     SP_EL1, x12
    add     x12, x12, x10
    msr     SP_EL0, x12

    //  A compatible hypervisor must be loaded at HYPERVISOR_LOAD_ADDRESS.  (A numeric constant, not a symbol, so
    //      `ldr =` is fine under rule R2.)

    ldr     x9, =HYPERVISOR_LOAD_ADDRESS
    ldr     w10, [x9, #HYPERVISOR_HDR_MAGIC]
    ldr     w11, =HYPERVISOR_IMAGE_MAGIC
    cmp     w10, w11
    b.ne    hypervisor_rejected
    ldrh    w10, [x9, #HYPERVISOR_HDR_ABI_MAJOR]
    cmp     w10, #HYPERVISOR_ABI_MAJOR
    b.ne    hypervisor_rejected
    ldr     w10, [x9, #HYPERVISOR_HDR_MEMORY_SIZE]
    ldr     w11, =HYPERVISOR_IMAGE_MAX
    cmp     w10, w11
    b.hi    hypervisor_rejected

    //  Install (or re-install) it on this core.  It owns every *_EL2 register from here on: HCR_EL2, CPTR_EL2,
    //      HSTR_EL2, CNTHCTL_EL2, CNTVOFF_EL2, SCTLR_EL2, VPIDR_EL2, VMPIDR_EL2.  Preserves x19-x29.

    ldr     w10, [x9, #HYPERVISOR_HDR_ENTRY_OFFSET]
    add     x9, x9, x10
    mov     x0, x20_boardHWId
    mov     x1, x19_coreNumber
    mov     x2, #HYPERVISOR_INSTALL_COLD
    blr     x9
    cbz     x0, hypervisor_installed

    //  Missing, incompatible, or the install failed.  A distinct label, so a parked core is easy to spot in GDB or
    //      QEMU -d.  No output: the UART isn't up yet.

hypervisor_rejected:
    b       ParkCore

hypervisor_installed:

    //  FP/SIMD always available at EL1 and EL0: every exception entry and task switch saves the registers

    mov     x9, #(3 << 20)
    msr     CPACR_EL1, x9

    //  Configure CPU for EL1 and EL0

    mov     x9, #0x0800
    movk    x9, #0x30d0, lsl #16
	orr     x9, x9, #(0x1 << 12)                                // Enable the instruction cache (D-cache enabled with MMU below)
    msr     SCTLR_EL1, x9

    //  Change execution level to EL1

    mov     x9, SPSR_EL2_VALUE
    msr     SPSR_EL2, x9
    adr     x9, running_in_el1                                  //  Load the EL2 exception return reg with the running_in_el1 symbol so we go there on eret
    msr     ELR_EL2, x9

    eret                                                        //  Exception level may only change on an exception return

running_in_el1:

    msr     fpcr, xzr                                           //  FPCR is UNKNOWN at reset

    //  Set up exception handlers

	adr	    x9, __exception_vectors
	msr	    VBAR_EL1, x9		                                //  Put the address of the exception vector table into VBAR_EL1

    //  When we set the SPSR_EL2 register to SPSR_EL2_VALUE above, the SPSR_EL2_EL1h bits are set which means
    //      that on the eret above, SPSel set to 1 for execution in EL1.  This matters as it will impact which 
    //      exception vector table entry is chosen when an exception (or interrupt) occurs.  If the exception
    //      is processed in EL1 with SPSel == 1, then the 'h' suffixed entries are used.
    //
    //  SPSel == 1 means each exception level will have its own stack pointer (SP).  I *think* this makes sense
    //      from a security standpoint as it eliminates a risk of a stack based attack in EL0 getting into EL1.
    //      The flip side is that we will have to handle the stacks individually and need to insure we do not
    //      overrun them.  Not setting up the SPs correctly should be a catastrophic error on startup.

    //  Continue on core zero, all other cores will spin until they get a jump address

    cbz x19_coreNumber, continue_on_core0

    //  Spin on the other cores until they get a jump address - probably from CoreExecute

    SetCoreState #CORE_SPINNING_IN_EL1

    mov     x10, x22_coreJumpTableAddress
    add     x10, x10, x19_coreNumber, lsl #3        //  Compute the address of the correct jump table slot, we need this in a register for the cache line invalidation  

el1_spin:

    SetCoreState #CORE_SPINNING_IN_EL1               //  re-assert: BSS clear may have wiped it
	wfe
    dc 		civac, x10                               //  Invalidate the cache line containing the jump address as it is written by the master core
	ldr     x9, [x10]
	cbz     x9, el1_spin

    //  Install the final tables core 0 built rather than the early ones - the early tables
    //      map the Videocore and DMA regions as write back RAM where the platform tables map
    //      them NORMAL_NO_CACHING, and the architecture makes no coherency guarantee for the
    //      same physical address carrying different attributes on different cores.
    //
    //  MMU and caches are off here, so the value comes from DRAM - same reason the jump table
    //      read above is preceded by a 'dc civac'.

    adrp    x11, __kernel_page_table_base
    add     x11, x11, :lo12:__kernel_page_table_base
    dc      civac, x11
    dsb     sy
    ldr     x1, [x11]                                           //  TTBR1: the kernel linear map
    cbnz    x1, use_page_tables_on_secondary_core

    //  Core 0 has not published yet: fall back to the early table in BOTH TTBRs.  Never
    //      mix the early table with a board's final table -- they give the VideoCore/DMA
    //      block different attributes (cached vs NORMAL_NO_CACHING), and the architecture
    //      does not keep two attribute sets on one physical page coherent.

    adrp    x1, __early_l1_page_table
    add     x1, x1, :lo12:__early_l1_page_table

use_page_tables_on_secondary_core:

    //  TTBR0 gets the SAME table as TTBR1 here -- BOTH paths above leave that table in x1
    //      -- which identity-maps this core's low PC.  The final TTBR0 (the all-zero
    //      __empty_user_page_table) is installed further down, AFTER the jump to the high
    //      VA: installing it now would unmap the very next instruction this core fetches.  Core 0 needs no such dance -- it
    //      reaches EnableMMUTables from MMUManager::Initialize(), already running high.

    mov     x0, x1

    bl      EnableMMUTables

    //  Same transition as core 0: rebase the stack, jump high, re-derive
    //      VBAR and the two table-base registers.

    ldr     x9, =S_KERNEL_VA_BASE
    add     x10, sp, x9
    mov     sp, x10
    ldr     x9, =secondary_running_at_high_va
    br      x9

secondary_running_at_high_va:

    //  Executing high now, so TTBR0 can drop the boot identity map and take
    //      __boot_ttbr0_base: the all-zero __empty_user_page_table, published by core 0
    //      (MemoryModel::BootTTBR0Physical()).


    adrp    x12, __boot_ttbr0_base
    add     x12, x12, :lo12:__boot_ttbr0_base
    dc      civac, x12
    dsb     sy
    ldr     x12, [x12]
    msr     ttbr0_el1, x12
    isb
    tlbi    vmalle1
    dsb     nsh
    isb

    adr     x9, __exception_vectors
    msr     VBAR_EL1, x9

    adrp    x21_coreStateTableAddress, __core_state
    add     x21_coreStateTableAddress, x21_coreStateTableAddress, :lo12:__core_state
    adrp    x22_coreJumpTableAddress, __core_jump_table
    add     x22_coreJumpTableAddress, x22_coreJumpTableAddress, :lo12:__core_jump_table

    //  Mark the core as having jumped to application code

    SetCoreState #CORE_JUMPED_TO_SECONDARY_MAIN

    //  Jump to the function pointed to by the jump table

	mov     x1, #0                                                  //  Clear the parameter registers
	mov     x2, #0
	mov     x3, #0
	mov     x4, #0
	mov     x5, #0
	mov     x6, #0
	mov     x7, #0

	//  x9 was trashed by the bl EnableMMUTables above (x9 is caller-saved per AAPCS64), so re-fetch the jump address.
	add     x15, x22_coreJumpTableAddress, x19_coreNumber, lsl #3
	ldr     x9, [x15]
	br      x9

    //  We should never get here, but if we do, park the core

    b       ParkCore

    //  Continue execution only on core 0

continue_on_core0:

    SetCoreState #CORE_INITIALIZING_KERNEL

    //  Save BEFORE GetBootTimeSettings: that function reads __hw_board_type from memory
    //  to select the MMIO base address.  Without this, __hw_board_type is 0 and the
    //  function calls park_core_on_error, producing no output.
    //  Note: BSS clear below will zero these globals again; they are re-saved afterwards.

    SaveBoardHWType
    SaveNumberOfCoresAvailable

    //  Get the board version, VC memory start, and kernel command line

    bl GetBootTimeSettings

    //  Enable the MMU before clearing BSS or running any C++ static constructors.
    //  Conservative 1:1 identity map (see SetupEarlyPageTables in mmu.S for region breakdown).
    //  InitializePlatform() will replace these tables with final platform-specific ones.

    bl      SetupEarlyPageTables

    adrp    x0, __early_l1_page_table
    add     x0, x0, :lo12:__early_l1_page_table
    mov     x1, x0                                              //  same table in both TTBRs (see address_space_layout.h)
    bl      EnableMMUTables

    //  Move to the high VA.  From here on -- BSS clear, static constructors,
    //      InitializePlatform -- every pointer C++ computes is a kernel VA.
    //
    //      `ldr x9, =label` is deliberate: it resolves to the LINKED (high) address,
    //      which is the destination.  The literal pool itself is reached PC-relatively.

    ldr     x9, =S_KERNEL_VA_BASE
    add     x10, sp, x9
    mov     sp, x10                                             //  the boot stack is in the image: rebase it
    ldr     x9, =core0_running_at_high_va
    br      x9

core0_running_at_high_va:

    //  Re-derive the three physical values still held from before the jump.  All were
    //      computed with adr/adrp at a physical PC; recomputing at a high PC gives high.

    adr     x9, __exception_vectors
    msr     VBAR_EL1, x9

    adrp    x21_coreStateTableAddress, __core_state
    add     x21_coreStateTableAddress, x21_coreStateTableAddress, :lo12:__core_state
    adrp    x22_coreJumpTableAddress, __core_jump_table
    add     x22_coreJumpTableAddress, x22_coreJumpTableAddress, :lo12:__core_jump_table

    //  Clear BSS -this code assumes BSS segments are a multiple of 8 bytes in length

    adrp    x9, __bss_start
    add     x9, x9, :lo12:__bss_start
    ldr     w10, =__bss_size_in_double_words                    //  LINKER-CONSTANT: a COUNT, not an address -- immediate load, not PC-relative (R2 n/a)
    cbz     w10, restore_globals_after_bss                      //  Skip the loop if the bss section is zero length
    
loop_for_bss_clear:

    str     xzr, [x9], #8                                       //  Set 8 bytes at a time - the section in the linker script must match
    sub     w10, w10, #1
    cbnz    w10, loop_for_bss_clear

restore_globals_after_bss:
    //  BSS clear zeroed __hw_board_type and __number_of_cores_available (both live in BSS).
    //  Restore from preserved registers: x20 = board HW id, x24 = number of cores.
    //  CoreExecute() reads __number_of_cores_available directly — must be non-zero.

    SaveBoardHWType
    SaveNumberOfCoresAvailable
    SaveFirmwareDeviceTree

    //  Initialize the C++ statics
    //      Use registers x25 and x26 to hold the start and end addresses of the C++ statics to be initialized
    //      as the intializers may modify registers below 19.  Registers 19->28 are 'callee saved' registers
    //      so the called functions are required to preserve their values.
    //
    //  There is an array of function pointers that are called to initialize the C++ statics.  The array is
    //      defined in the linker script and the start and end addresses are passed to this code in the
    //      using symbols.  The code below loads the start and end addresses and loops over each - so long as
    //      there are > 0 initializers.

initialize_cpp_statics:

    adrp    x25, __init_array_start
    add     x25, x25, :lo12:__init_array_start
    adrp    x26, __init_array_end
    add     x26, x26, :lo12:__init_array_end
    cmp     x25, x26
    beq     start_additional_cores

loop_for_next_static_initializer:
    
    ldr     x0, [x25], 8                                        //  Load the next initializer function address into x0
    blr     x0                                                  //  Call the initializer function
    cmp     x25, x26
    bne     loop_for_next_static_initializer

    //  Bring the other cores out of their spin loops

start_additional_cores:

    //  Nothing to do when only one core is available.  The loop below is a
    //      do-while: it falls into wait_core_ack for core 1 BEFORE ever testing
    //      x24_numberOfCoresAvailable, so without this guard a single-core
    //      configuration blocks forever waiting on a core that was never started.

    cmp     x24_numberOfCoresAvailable, #1
    b.ls    additional_cores_started

    mov x9, #1                                                 //  Start with core 1

start_next_core:

    cmp     x20_boardHWId, #RPI_BOARD_ENUM_RPI5
    b.ne    check_el2_spin_table

    //  EL3 arrival: all cores started by supervisor; fall through to the shared EL3 wait path.
    //  EL2-only arrival: only core 0 reached EL3; secondary cores are held by firmware and
    //      need releasing via PSCI CPU_ON below.

    cbnz    x23_arrivedInEL3, check_el2_spin_table      //  EL3: same wait as RPi3/4

    //  EL2-only: secondary cores held by firmware; start via PSCI CPU_ON

    ldr     x0, =0xC4000003
    lsl     x1, x9, #8                                  //  A76 DynamIQ: target core index in MPIDR Aff1 (bits 15:8)
    ldr     x2, =running_in_el2                         //  PHYSICAL-ENTRY-POINT: converted to physical just below
    ldr     x16, =S_KERNEL_VA_BASE
    sub     x2, x2, x16                                 //  target core starts with its MMU off, so it needs a physical entry (R1)
    mov     x3, #0                                      //  context_id - unused
    smc     #0
    mov     w25, w0                                     //  save the PSCI CPU_ON return status
    cbnz    w25, next_core
    mrs     x13, cntpct_el0
    ldr     x14, =270000000
    add     x14, x14, x13

rpi5_wait_core_ack:

    GetCoreState x9
    cmp     w0, #CORE_SPINNING_IN_EL1
    b.eq    next_core
    mrs     x13, cntpct_el0
    cmp     x13, x14
    b.lo    rpi5_wait_core_ack
    b       next_core

check_el2_spin_table:

    cmp     x23_arrivedInEL3, #1
    b.ne    write_spin_table
    sev                                                 //  wake secondary cores: after BSS clear they re-assert CORE_SPINNING_IN_EL1
    b       wait_core_ack

write_spin_table:

    mov     x10, #supervisor_el2_spin_table
    ldr     x11, =running_in_el2                        //  PHYSICAL-ENTRY-POINT: converted to physical just below
    ldr     x16, =S_KERNEL_VA_BASE
    sub     x11, x11, x16                               //  target core starts with its MMU off, so it needs a physical entry (R1)
    add     x12, x10, x9, lsl #3
    str     x11, [x12]
    dc      civac, x12                                  //  flush: MMU is on when this runs
    dsb     sy
    sev

wait_core_ack:

    GetCoreState x9
    cmp     w0, #CORE_SPINNING_IN_EL1
    bne     wait_core_ack

next_core:

    add x9, x9, #1
    cmp x9, x24_numberOfCoresAvailable                  //  Loop until all cores are started
    b.lo start_next_core

additional_cores_started:

    //  Initialize the platform

    bl      InitializePlatform

    //  Jump to the kernel main function, must have C style linkage

    SetCoreState #CORE_JUMPED_TO_KERNEL_MAIN

    bl      kernel_main

    //  If execution returns from the kernel main, then halt the core

    b       ParkCore



