// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    void *memcpy(void *destination, const void *source, size_t length);
    void *memmove(void *destination, const void *source, size_t length);
    void *memset(void *destination, int value, size_t length);
    int memcmp(const void *left, const void *right, size_t length);
    size_t strnlen(const char *text, size_t maximum);

#ifdef __cplusplus
}
#endif
