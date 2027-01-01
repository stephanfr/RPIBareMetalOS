//	The symbols below come from Leon de Boer's RPi-SmartStart project.
//		Only the MMU helper symbols and MMU enable code are used.

//"+++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++"
//"																			"			
//"      Filename: smartstart64.s											"
//"      Copyright(c): Leon de Boer(LdB) 2017, 2018, 2019					"
//"      Version: 2.14														"
//"																			"		
//"***************[ THIS CODE IS FREEWARE UNDER CC Attribution]*************"
//"																			"
//"    This sourcecode is released for the purpose to promote programming   "
//"  on the Raspberry Pi. You may redistribute it and/or modify with the    "
//"  following disclaimer and condition.									"
//"																			"
//"      The SOURCE CODE is distributed "AS IS" WITHOUT WARRANTIES AS TO	"
//"   PERFORMANCE OF MERCHANTABILITY WHETHER EXPRESSED OR IMPLIED.			"
//"   Redistributions of source code must retain the copyright notices to	"
//"   maintain the author credit (attribution) .							"
//"																			"
//"*************************************************************************"

#include "os_memory_config.h"

/*++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++}
{			MMU HELPER ROUTINES PROVIDE BY RPi-SmartStart API			    }
{++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++*/
.equ MT_DEVICE_NGNRNE,	0
.equ MT_DEVICE_NGNRE,	1
.equ MT_DEVICE_GRE,		2
.equ MT_NORMAL_NC,		3
.equ MT_NORMAL,		    4

// Early page table descriptor templates — indices must match MAIR1VAL byte slots above.
// NORMAL block: AttrIndx=4(MT_NORMAL), AP=EL1-RW(0), SH=InnerShareable(3), AF=1, BlockDesc(1)

.equ EARLY_NORMAL_DESC,    ((MT_NORMAL << 2) | (3 << 8) | (1 << 10) | 1)	// DEVICE block: AttrIndx=0(MT_DEVICE_NGNRNE), SH=NonShareable(0), AF=1, BlockDesc(1)
.equ EARLY_DEVICE_DESC,    ((MT_DEVICE_NGNRNE << 2) | (1 << 10) | 1)		// L1 table descriptor: NSTable=1 (bit 63, stored as top 16-bit word for movk), EntryType=TABLE(3)
.equ EARLY_L1_TABLE_FLAGS_HI, 0x8000										// L2 region boundaries (2MB block indices)
.equ EARLY_DEVICE_1_START, (0x3F000000 / 0x200000)   						// 504:  RPi3 peripherals start
.equ EARLY_NORMAL_2_START, ((0x40000000 + 0x200000) / 0x200000)   			// 513:  RAM above 1GB starts
.equ EARLY_DEVICE_2_START, (0xFC000000 / 0x200000)   						// 2016: RPi4 peripherals start
.equ EARLY_L2_ENTRY_COUNT, (4 * 512)                 						// 2048: covers 0-4GB
.equ EARLY_RPI5_PERIPHERAL_L1_START, 64    									// 0x10_00000000-0x10_3FFFFFFF: SD/EMMC, DMA, PCIe, USB
.equ EARLY_RPI5_PERIPHERAL_L1_END,   66    									// exclusive; index 65 = 0x10_40000000-0x10_7FFFFFFF: system timer, L1 intc, power mgr, GIC, mailbox
.equ EARLY_RPI5_RP1_WINDOW_L1_START, 124   									// 0x1F_00000000-0x1F_FFFFFFFF: RP1 PCIe outbound window (~4GB)
.equ EARLY_RPI5_RP1_WINDOW_L1_END,   128

.equ MAIR1VAL, ( (0x00ul << (MT_DEVICE_NGNRNE * 8)) |\
                 (0x04ul << (MT_DEVICE_NGNRE * 8)) |\
				 (0x0cul << (MT_DEVICE_GRE * 8)) |\
                 (0x44ul << (MT_NORMAL_NC * 8)) |\
				 (0xfful << (MT_NORMAL * 8)) )

   // Specify mapping characteristics in translate control register

#define TCREL1VAL  ( (0b00LL << 37)  |  /* TBI=0, no tagging */\
					 (0b010LL << 32) |  /* IPS= 40 bit (0b010), widened for RPi5's ~128GiB GIC/peripheral addresses */\
					 (0b10LL << 30)  |  /* TG1=4k ... options are 10=4KB, 01=16KB, 11=64KB ... take care differs from TG0 */\
					 (0b11LL << 28)  |  /* SH1=3 inner ... options 00 = Non-shareable, 01 = INVALID, 10 = Outer Shareable, 11 = Inner Shareable */\
					 (0b01LL << 26)  |  /* ORGN1=1 write back .. options 00 = Non-cacheable, 01 = Write back cacheable, 10 = Write thru cacheable, 11 = Write Back Non-cacheable */\
					 (0b01LL << 24)  |  /* IRGN1=1 write back .. options 00 = Non-cacheable, 01 = Write back cacheable, 10 = Write thru cacheable, 11 = Write Back Non-cacheable */\
					 (0b0LL  << 23)  |  /* EPD1 ... Translation table walk disable for translations using TTBR1_EL1  0 = walk, 1 = generate fault */\
					 (25LL   << 16)  |  /* T1SZ=25 (512G) ... The region size is 2 POWER (64-T1SZ) bytes */\
					 (0b00LL << 14)  |  /* TG0=4k  ... options are 00=4KB, 01=64KB, 10=16KB,  ... take care differs from TG1 */\
					 (0b11LL << 12)  |  /* SH0=3 inner ... .. options 00 = Non-shareable, 01 = INVALID, 10 = Outer Shareable, 11 = Inner Shareable */\
					 (0b01LL << 10)  |  /* ORGN0=1 write back .. options 00 = Non-cacheable, 01 = Write back cacheable, 10 = Write thru cacheable, 11 = Write Back Non-cacheable */\
					 (0b01LL << 8)   |  /* IRGN0=1 write back .. options 00 = Non-cacheable, 01 = Write back cacheable, 10 = Write thru cacheable, 11 = Write Back Non-cacheable */\
					 (1LL    << 36)  |  /* AS=1: 16-bit ASIDs in TTBR0[63:48], one per user address space */\
					 (0b0LL  << 7)   |  /* EPD0=0: walks enabled.  TTBR0 is never zero -- kernel tasks get __empty_user_page_table */\
                     (25LL   << 0) ) 	/* T0SZ=25 (512G)  ... The region size is 2 POWER (64-T0SZ) bytes */
				     
    //  Ordinary Access Alignment (A) is not set in SCTLREL1VAL so that exceptions are not generated for unaligned
    //      memory access by default.  There is a kernel command line option to enable it which will cause exceptions
    //      to be generated and the OS to halt if unaligned memory access is attempted.  The intent is that the kernel
    //      should have correct alignment all the time internally but we do not want to have the same requirement for user code.

#define SCTLREL1VAL ( (0xC00800) |		/* set mandatory reserved bits */\
					  (1 << 12)  |      /* I, Instruction cache enable. This is an enable bit for instruction caches at EL0 and EL1 */\
					  (1 << 4)   |		/* SA0, Stack Alignment Check Enable for EL0 */\
					  (1 << 3)   |		/* SA, Stack Alignment Check Enable */\
					  (1 << 2)   |		/* C, Data cache enable. This is an enable bit for data caches at EL0 and EL1 */\
					  (1 << 0) )		/* set M, enable MMU */

.globl EnableMMUTables;
.align	4

EnableMMUTables:

	//  A null translation table is a programming error, never a runtime state.

	cbz     x0, ParkCore
	cbz     x1, ParkCore

	dsb     sy

	// Set memory attribute register

	ldr     x2, =MAIR1VAL
	msr     mair_el1, x2

	// Install translation table bases

	msr     ttbr0_el1, x0
	msr     ttbr1_el1, x1
	isb

	// Set translation control register

	ldr     x0, =TCREL1VAL
	msr     tcr_el1, x0
	isb

	// Invalidate all EL1 TLB entries before (re-)enabling the MMU.
	// Required by ARM ARM when changing TTBR or enabling translation.

	tlbi    vmalle1
	dsb     sy
	isb

	// Enable MMU, D-cache, and I-cache atomically

	mrs     x0, sctlr_el1
	ldr     x1, =SCTLREL1VAL
	orr     x0, x0, x1

	//  Runtime opt-in: __strict_alignment_enabled is set by MMUManager::Initialize()
	//      from the "strict_align=1" kernel command-line flag before
	//      it calls EnableMMU(). Default (0/unset) leaves SCTLR_EL1.A clear -- ordinary
	//      unaligned accesses are tolerated, matching a normal production ARM64 kernel.

	adrp    x2, __strict_alignment_enabled
	ldr     w2, [x2, :lo12:__strict_alignment_enabled]
	cbz     w2, 1f
	orr     x0, x0, #(1 << 1)
    
1:
	msr     sctlr_el1, x0
	isb                         // flush pipeline after MMU enable

	ret
.ltorg


//	void ReplaceEarlyPageTables(uint64_t empty_ttbr0, uint64_t kernel_ttbr1);
//
//	The early tables map the kernel in 2 MB blocks and the final ones partly in 4 KB pages.  A TLB may not hold both sizes
//		for one address, so TTBR1 goes through the empty table while this runs from the early identity map in TTBR0.
.align	4
.globl ReplaceEarlyPageTables

ReplaceEarlyPageTables:
	cbz     x0, ParkCore
	cbz     x1, ParkCore

	dsb     sy                          //	the new tables visible to the table walker

	ldr     x3, =S_KERNEL_VA_BASE
	adr     x4, 1f
	sub     x4, x4, x3
	br      x4

1:                                      //	low: no stack and no kernel address until 2
	msr     ttbr1_el1, x0
	isb
	tlbi    vmalle1
	dsb     nsh
	isb
	msr     ttbr1_el1, x1
	isb

	adr     x4, 2f
	add     x4, x4, x3
	br      x4

2:
	msr     ttbr0_el1, x0
	isb
	tlbi    vmalle1
	dsb     nsh
	isb
	ret
.ltorg


//	void ForbidWritableExecution();
.align	4
.globl ForbidWritableExecution

ForbidWritableExecution:
	mrs     x0, sctlr_el1
	orr     x0, x0, #(1 << 19)          //	WXN
	msr     sctlr_el1, x0
	isb
	tlbi    vmalle1                     //	WXN may be cached in the TLB
	dsb     nsh
	isb
	ret


//	void SwitchUserAddressSpace(uint64_t ttbr0_value);   ASID in [63:48], PHYSICAL L1 in [47:0]
.align	4
.globl SwitchUserAddressSpace

SwitchUserAddressSpace:
	dsb     ishst                       //	page-table writes visible before the switch
	msr     ttbr0_el1, x0
	isb
	ret
.ltorg


//	uint32_t ARMaddrToGPUaddr (void* ARMaddress);
.align	4
.globl ARMaddrToGPUaddr;

ARMaddrToGPUaddr:
	mov x1, #0xC0000000						//	ARM to VC conversion value
	orr x0, x0, x1							//	Create bus address
	ret
.ltorg


//	void* GPUaddrToARMaddr (uint32_t GPUaddress);
.align	4
.globl GPUaddrToARMaddr;

GPUaddrToARMaddr:
	mov x1, ~0xC0000000						//	ARM to VC conversion value	
	and x0, x0, x1							//	Create arm address
	ret
.ltorg


//	uint64_t GetPhysicalAddress (uint64_t virtualAddress);
.align	4
.global GetPhysicalAddress

GetPhysicalAddress:
	mov		x1, x0
	at		S1E1R, x0
	mrs		x0, PAR_EL1
	and		x0, x0, #0x000FFFFFFFFFF000
	and		x1, x1, #0x0000000000000FFF
	orr		x0, x0, x1
	ret
.ltorg


// void SetupEarlyPageTables(void)
//
// Builds a conservative 1:1 identity-mapped page table before any C++ code
// 	runs.  Memory map (2MB blocks unless noted):
//
//   [0x000, 0x1F8): NORMAL  0x00000000-0x3EFFFFFF  (RAM, both boards)
//   [0x1F8, 0x200): DEVICE  0x3F000000-0x3FFFFFFF  (RPi3 peripherals)
//   [0x200, 0x7E0): NORMAL  0x40000000-0xFBFFFFFF  (RAM above 1GB on RPi4)
//   [0x7E0, 0x800): DEVICE  0xFC000000-0xFFFFFFFF  (RPi4 peripherals)
//   L1[65]:         DEVICE  0x10_40000000-0x10_7FFFFFFF (1GB block, RPi5 legacy
//                    peripherals/GIC/mailbox -- real registers start at 0x10_7c000000,
//                    inside this block, not at its start)
//   L1[124-127]:    DEVICE  0x1F_00000000-0x1F_FFFFFFFF (4x 1GB blocks, RPi5 RP1
//                    PCIe outbound window)
//
// Leaf function: uses x0-x8, preserves x19-x30.

.global SetupEarlyPageTables
.align 4

SetupEarlyPageTables:
    // Zero both tables (L1 + L2)
    adrp    x0, __early_l1_page_table
    add     x0, x0, :lo12:__early_l1_page_table
    adrp    x1, __early_page_tables_end
    add     x1, x1, :lo12:__early_page_tables_end

.Lzero_early_tables:
    str     xzr, [x0], #8
    cmp     x0, x1
    b.lo    .Lzero_early_tables

    // Build L2 entries: 2048 x 2MB blocks covering 0-4GB
    adrp    x0, __early_l2_page_table
    add     x0, x0, :lo12:__early_l2_page_table    // x0 = L2 table base
    mov     x3, #EARLY_NORMAL_DESC                  // x3 = NORMAL descriptor template
    mov     x4, #EARLY_DEVICE_DESC                  // x4 = DEVICE descriptor template
    mov     x5, #0                                  // x5 = entry index i

.Ll2_entry_loop:
    cmp     x5, #EARLY_DEVICE_1_START               // i < 0x1F8?
    b.lo    .Ll2_use_normal
    cmp     x5, #EARLY_NORMAL_2_START               // i < 0x200?
    b.lo    .Ll2_use_device
    cmp     x5, #EARLY_DEVICE_2_START               // i < 0x7E0?
    b.lo    .Ll2_use_normal
    b       .Ll2_use_device

.Ll2_use_normal:
    mov     x6, x3
    b       .Ll2_build_entry

.Ll2_use_device:
    mov     x6, x4

.Ll2_build_entry:
    orr     x6, x6, x5, lsl #21                    // insert physical address (i * 2MB) at bits[47:21]
    str     x6, [x0, x5, lsl #3]                   // store to L2[i]
    add     x5, x5, #1
    cmp     x5, #EARLY_L2_ENTRY_COUNT
    b.lo    .Ll2_entry_loop

    // Build 4 L1 entries pointing to consecutive 512-entry L2 sub-tables
    adrp    x0, __early_l1_page_table
    add     x0, x0, :lo12:__early_l1_page_table    	// x0 = L1 table base
    adrp    x2, __early_l2_page_table
    add     x2, x2, :lo12:__early_l2_page_table    	// x2 = first L2 sub-table address
    mov     x3, #3                                  // bits[1:0] = 0b11 (table descriptor)
    movk    x3, #EARLY_L1_TABLE_FLAGS_HI, lsl #48  	// bit[63] = NSTable = 1
    mov     x4, #0                                  // x4 = L1 entry index

.Ll1_entry_loop:
    orr     x5, x3, x2                             	// L1[i] = flags | L2 sub-table phys addr
    str     x5, [x0, x4, lsl #3]
    add     x2, x2, #4096                         // next sub-table (512 entries * 8 bytes)
    add     x4, x4, #1
    cmp     x4, #4
    b.lo    .Ll1_entry_loop
	
	// RPi5-specific 1GB L1 BLOCK descriptors -- bypass the 2MB L2 scheme
    // entirely for these; covering ~1TiB of address space at 2MB granularity
    // would need an impractically large table. Harmless for RPi3/RPi4: they
    // never generate an access anywhere near these physical addresses, and
    // x0 here still holds the L1 table base from the loop just above.

    mov     x6, #EARLY_DEVICE_DESC                       // x6 = DEVICE descriptor template (block, L1 granule)

    mov     x7, #EARLY_RPI5_PERIPHERAL_L1_START

.Lperipheral_window_loop:
    orr     x8, x6, x7, lsl #30                          // insert physical base (index << 30) at bits[47:30]
    str     x8, [x0, x7, lsl #3]                         // L1[index] = SoC peripheral device block (64=SD/DMA/PCIe, 65=GIC/mailbox)
    add     x7, x7, #1
    cmp     x7, #EARLY_RPI5_PERIPHERAL_L1_END
    b.lo    .Lperipheral_window_loop

    mov     x7, #EARLY_RPI5_RP1_WINDOW_L1_START

.Lrp1_window_loop:
    orr     x8, x6, x7, lsl #30
    str     x8, [x0, x7, lsl #3]
    add     x7, x7, #1
    cmp     x7, #EARLY_RPI5_RP1_WINDOW_L1_END
    b.lo    .Lrp1_window_loop

    dsb     sy                                      // ensure all table writes complete before caller enables MMU
    ret
.ltorg

