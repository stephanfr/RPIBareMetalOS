// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  An image UPDATE_PREPARE accepts once it is signed, for `test hypervisor`.  UPDATE_COMMIT refuses it, as it doesn't carry
//      EL2's tables, so its one instruction never runs.

#include "hypervisor_config.h"
#include "signed_image.h"

    .word   HYPERVISOR_IMAGE_MAGIC
    .hword  HYPERVISOR_HEADER_VERSION, 0
    .hword  HYPERVISOR_ABI_MAJOR, HYPERVISOR_ABI_MINOR
    .word   HYPERVISOR_HDR_SIZE                                //  entry offset
    .word   HYPERVISOR_UPDATE_TEST_IMAGE_SIZE                  //  bytes in the image
    .word   HYPERVISOR_UPDATE_TEST_IMAGE_SIZE                  //  image + stacks
    .word   UPDATE_TEST_IMAGE_VERSION                          //  from the Makefile
    .hword  0, 0xFFFF                                          //  any state layout: the running hypervisor may be another build's

    .org    HYPERVISOR_HDR_SIZE
    b       .

    .org    HYPERVISOR_UPDATE_TEST_IMAGE_SIZE
