// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The driver files linked into the kernel (task/embedded_images.h).  Paths are relative to rpibaremetalos/, where
//      make runs; the Makefile rebuilds this object when an image changes.

    .section .rodata.drivers, "a"

    .balign 4096
    .globl  __embedded_test_echo_start
__embedded_test_echo_start:
    .incbin "build/user/test_echo.drv"
    .globl  __embedded_test_echo_end
__embedded_test_echo_end:

    .balign 4096
    .globl  __embedded_test_echo_altered_start
__embedded_test_echo_altered_start:
    .incbin "build/user/test_echo_altered.drv"
    .globl  __embedded_test_echo_altered_end
__embedded_test_echo_altered_end:

    .balign 4096
    .globl  __embedded_hw_rng_start
__embedded_hw_rng_start:
    .incbin "build/user/hw_rng.drv"
    .globl  __embedded_hw_rng_end
__embedded_hw_rng_end:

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
    .globl  __embedded_test_nic_start
__embedded_test_nic_start:
    .incbin "build/user/test_nic.drv"
    .globl  __embedded_test_nic_end
__embedded_test_nic_end:

    .balign 4096
    .globl  __embedded_wifi_start
__embedded_wifi_start:
    .incbin "build/user/wifi.drv"
    .globl  __embedded_wifi_end
__embedded_wifi_end:

    .balign 4096
    .globl  __embedded_usb_start
__embedded_usb_start:
    .incbin "build/user/usb.drv"
    .globl  __embedded_usb_end
__embedded_usb_end:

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
