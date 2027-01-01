// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What a program is told as it starts: a read-only page at S_USER_START_BASE, whose address is main()'s argument.  Part
//      of the user ABI (include/uapi): plain C, also included by the kernel, which fills it in.

#include <stdint.h>

//  Raised when a program built for the old value would no longer run.  The record of each driver and service carries it.

#define USER_ABI_VERSION            4

#define START_RANDOM_SIZE           32

typedef struct StartInformation
{
    uint32_t size_;         //  of what the kernel filled in: a field past it is one this kernel doesn't know
    uint32_t abi_version_;
    uint64_t argument_;

    //  Seeds the program's own generator.  Different at every start, and fit for keys on a board with a hardware RNG.

    uint8_t random_[START_RANDOM_SIZE];

    uint32_t board_type_;   //  3, 4 or 5: the Raspberry Pi's model
    uint32_t reserved_;

    //  The most of each, in bytes.  Memory is used only once it is touched, and may run out sooner.

    uint64_t heap_limit_;
    uint64_t stack_limit_;
} StartInformation;

#ifdef __cplusplus
static_assert(sizeof(StartInformation) == 72, "fields are only added, at the end");
#else
_Static_assert(sizeof(StartInformation) == 72, "fields are only added, at the end");
#endif
