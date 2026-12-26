// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  What `test hypervisor` stages as live updates (task/embedded_images.h).  Paths are relative to rpibaremetalos/, where
//      make runs; the Makefile rebuilds this object when an image changes.

    .section .rodata.embedded, "a"

    .balign 4096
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
