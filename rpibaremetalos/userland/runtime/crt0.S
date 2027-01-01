// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "system_calls.h"
#include "user_image.h"

    .section .text.header, "a"
    .quad   S_USER_IMAGE_MAGIC
    .quad   __text_size
    .quad   __stats_size
    .quad   __data_size
    .quad   __bss_size

    .section .text.start, "ax"
    .globl  _start
_start:
    mov     x19, x0                     //  the start information, kept across the C++ constructors
    adrp    x20, __init_array_start
    add     x20, x20, :lo12:__init_array_start
    adrp    x21, __init_array_end
    add     x21, x21, :lo12:__init_array_end
2:  cmp     x20, x21
    b.hs    3f
    ldr     x9, [x20], #8
    blr     x9
    b       2b
3:  mov     x0, x19
    bl      main
    mov     w8, #SYS_EXIT_NUMBER
    svc     #0
1:  b       1b
