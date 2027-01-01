// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The start of kernel8.img, shared by the kernel (start.S) and the supervisor, which checks its signature.  #defines
//      only, as in hypervisor_config.h.

#define KERNEL_LOAD_ADDRESS 0x80000
#define KERNEL_IMAGE_MAX 0x2000000 //  the longest kernel8.img the supervisor takes

//  Byte offsets in the image.  The word at 0x38 stays 0: the arm64 Linux image magic goes there, and the firmware may
//      act on it.  The signed-image header (crypto/include/signed_image.h) is at KERNEL_HDR_SIGNED.

#define KERNEL_HDR_IMAGE_VERSION 0x08
#define KERNEL_HDR_SIGNED 0x40
#define KERNEL_HDR_SIZE 0xC0

#define KERNEL_IMAGE_VERSION 1

//  The supervisor boots no kernel below this, however well signed.  Raising it retires the images before it.

#define KERNEL_MINIMUM_VERSION 1
