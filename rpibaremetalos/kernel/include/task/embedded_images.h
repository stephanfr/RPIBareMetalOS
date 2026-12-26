// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Driver files linked into the kernel image (kernel/src/asm/embedded_images.S): those needed to reach the SD card,
//      where the other drivers are.  The loader takes "embedded:<name>" for one
//      of them.  The update_test_*.bin images among them are not drivers: `test hypervisor` stages those.

#include <stddef.h>
#include <stdint.h>

constexpr char EMBEDDED_IMAGE_PREFIX[] = "embedded:";

struct EmbeddedImage
{
    const char *name;
    const uint8_t *image;               //  page aligned, in the kernel's read-only data
    size_t size;
};

//  False when no image has that name.

bool FindEmbeddedImage(const char *name, EmbeddedImage &image);
