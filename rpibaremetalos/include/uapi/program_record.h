// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the file of a system program, a driver or a service, says about it.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//      [ signed-image header ][ record, to PROGRAM_FILE_IMAGE_OFFSET ][ user image (user_image.h) ]
//
//  One signature covers all of it, so a program's grants can't be altered, nor its image given another's.  The kernel
//      refuses a grant beyond what it keeps for the program of that name.
//
//  A driver's file is <name>.drv, and its record is userland/drivers/records/<name>.c.  A service's are <name>.svc and
//      userland/services/records/<name>.c.
//
//      PROGRAM_RECORD = {PROGRAM_RECORD_HEADER, .kind_ = PROGRAM_KIND_DRIVER, .version_ = 1, .name_ = "hw-rng", .serves_ = {CHANNEL_NAME_HW_RNG}};
//
//  A service that uses sc_Malloc() says how much in max_heap_: without it, it gets none.  A driver may have no heap and no rights to
//      the system, and a service no device.

#include <stdint.h>

#include "start_information.h"

#define PROGRAM_RECORD_MAGIC        0x56524452  /* "RDRV" */
#define PROGRAM_NAME_LENGTH         32          /* including the terminating NUL, as channel and device names are */

#define PROGRAM_FILE_RECORD_OFFSET  0x80        /* SIGNED_IMAGE_HEADER_SIZE */
#define PROGRAM_FILE_IMAGE_OFFSET   0x1000

#define PROGRAM_KIND_DRIVER         1
#define PROGRAM_KIND_SERVICE        2

#define PROGRAM_RECORD_MAX_DEVICES  4
#define PROGRAM_RECORD_MAX_SERVES   2
#define PROGRAM_RECORD_MAX_CALLS    8

#define PROGRAM_RECORD_FIELDS_SIZE  (16 + PROGRAM_NAME_LENGTH * (1 + PROGRAM_RECORD_MAX_DEVICES + PROGRAM_RECORD_MAX_SERVES + PROGRAM_RECORD_MAX_CALLS) + 8 + 4 + 4)

typedef struct ProgramRecord
{
    uint32_t magic_;
    uint32_t version_;      //  the program's own: the kernel refuses one below its minimum
    uint32_t abi_version_;
    uint32_t kind_;         //  PROGRAM_KIND_*
    char name_[PROGRAM_NAME_LENGTH];

    //  Names, the unused ones empty.  A device's name on another board than this one is ignored.

    char devices_[PROGRAM_RECORD_MAX_DEVICES][PROGRAM_NAME_LENGTH];
    char serves_[PROGRAM_RECORD_MAX_SERVES][PROGRAM_NAME_LENGTH];
    char calls_[PROGRAM_RECORD_MAX_CALLS][PROGRAM_NAME_LENGTH];

    uint64_t max_heap_;     //  bytes, a whole number of pages

    //  Of what it passes on in a swap that its clients would miss (program_swap.h), 0 for nothing.  A program isn't swapped for one
    //      with another layout, unless the operator gives up its state.

    uint32_t state_layout_;

    uint32_t system_;       //  SYSTEM_* rights (management.h)

    //  Zero, or the kernel refuses the file: a field added here means nothing to an older kernel.

    uint8_t reserved_fields_[PROGRAM_FILE_IMAGE_OFFSET - PROGRAM_FILE_RECORD_OFFSET - PROGRAM_RECORD_FIELDS_SIZE];
} ProgramRecord;

#ifdef __cplusplus
static_assert(sizeof(ProgramRecord) == PROGRAM_FILE_IMAGE_OFFSET - PROGRAM_FILE_RECORD_OFFSET, "the record reaches the image");
#else
_Static_assert(sizeof(ProgramRecord) == PROGRAM_FILE_IMAGE_OFFSET - PROGRAM_FILE_RECORD_OFFSET, "the record reaches the image");
#endif

#define PROGRAM_RECORD              const ProgramRecord program_record __attribute__((section(".program_record"), used))
#define PROGRAM_RECORD_HEADER       .magic_ = PROGRAM_RECORD_MAGIC, .abi_version_ = USER_ABI_VERSION
