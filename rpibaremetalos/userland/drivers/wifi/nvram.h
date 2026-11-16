// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The chip's NVRAM file as its firmware takes it from the top of RAM.  Pure C, so the host tests compile it as it is.

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

//  The text's "name=value" lines, without comments, blank lines or carriage returns, each ended by a NUL; then NULs to
//      a multiple of 4 (at least one); then the length token, the length in words in its low half and their
//      complement in its high half, little-endian.  The bytes written, or 0 if they don't fit 'capacity'.

uint32_t NvramCondense(const uint8_t *text, uint32_t length, uint8_t *out, uint32_t capacity);

#ifdef __cplusplus
}
#endif
