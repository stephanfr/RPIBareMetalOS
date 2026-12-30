// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Where the firmware puts boot_bundle.bin (config.txt's initramfs line): what must be in memory before the SD card can be
//      read.  #defines only, as in hypervisor_config.h.
//
//      [ hypervisor.bin ][ a signed program file (uapi/program_record.h) ]...[ a page of zeros ]
//
//  Each starts on a page, and its own signed header gives its length.  The supervisor copies the hypervisor to where it
//      runs, and the kernel keeps the rest for good: a program that exits is started from here again.

#define BOOT_BUNDLE_ADDRESS 0x8000000
#define BOOT_BUNDLE_SIZE 0x200000 //  one level-2 block, so the kernel can map it read-only
#define BOOT_BUNDLE_ALIGNMENT 0x1000
