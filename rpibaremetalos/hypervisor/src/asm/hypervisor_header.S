// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The image header at the start of hypervisor.bin.  start.S checks the magic, the ABI major and the memory
//      size before it calls the entry point.  Linked at a fixed address, so the differences resolve at link time.

#include "hypervisor_config.h"
#include "signed_image.h"

.section ".header", "a", %progbits

0:  .word   HYPERVISOR_IMAGE_MAGIC
    .hword  HYPERVISOR_HEADER_VERSION, 0
    .hword  HYPERVISOR_ABI_MAJOR, HYPERVISOR_ABI_MINOR
    .word   HypervisorInstall - HYPERVISOR_LOAD_ADDRESS        //  entry offset
    .word   __hyp_image_end - HYPERVISOR_LOAD_ADDRESS          //  bytes in hypervisor.bin
    .word   __hyp_end - HYPERVISOR_LOAD_ADDRESS                //  image + stacks
    .word   HYPERVISOR_BUILD_VERSION
    .hword  HYPERVISOR_STATE_LAYOUT_MIN_IMPORTABLE, HYPERVISOR_STATE_LAYOUT_VERSION
    .fill   HYPERVISOR_HDR_SIGNED - (. - 0b), 1, 0
    .fill   SIGNED_IMAGE_HEADER_SIZE, 1, 0                     //  crypto/tools/signing_tool.py fills this in

.if (. - 0b) != HYPERVISOR_HDR_SIZE
    .error "the image header's size changed"
.endif
