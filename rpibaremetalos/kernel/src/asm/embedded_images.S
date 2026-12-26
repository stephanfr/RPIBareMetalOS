// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The driver files linked into the kernel (task/embedded_images.h).  Paths are relative to rpibaremetalos/, where
//      make runs; the Makefile rebuilds this object when an image changes.

    .section .rodata.drivers, "a"

    .balign 4096
    .globl  __embedded_console_start
__embedded_console_start:
    .incbin "build/user/console.drv"
    .globl  __embedded_console_end
__embedded_console_end:

    .balign 4096
    .globl  __embedded_sd_card_start
__embedded_sd_card_start:
    .incbin "build/user/sd_card.drv"
    .globl  __embedded_sd_card_end
__embedded_sd_card_end:

    .balign 4096

//  Not drivers: what `test hypervisor` stages as live updates.

    .globl  __embedded_update_test_valid_start
__embedded_update_test_valid_start:
    .incbin "hypervisor/image/update_test_valid.bin"
    .globl  __embedded_update_test_valid_end
__embedded_update_test_valid_end:

    .globl  __embedded_update_test_old_start
__embedded_update_test_old_start:
    .incbin "hypervisor/image/update_test_old.bin"
    .globl  __embedded_update_test_old_end
__embedded_update_test_old_end:

    .globl  __embedded_update_test_kernel_start
__embedded_update_test_kernel_start:
    .incbin "hypervisor/image/update_test_kernel.bin"
    .globl  __embedded_update_test_kernel_end
__embedded_update_test_kernel_end:

    .balign 4096
