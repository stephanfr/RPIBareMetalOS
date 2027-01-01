// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Images linked into the kernel (kernel/src/asm/embedded_images.S): the update_test_*.bin that `test hypervisor` stages as
//      live updates.

#include <stddef.h>
#include <stdint.h>

struct EmbeddedImage
{
    const char *name;
    const uint8_t *image;               //  in the kernel's read-only data
    size_t size;
};

//  False when no image has that name.

bool FindEmbeddedImage(const char *name, EmbeddedImage &image);
