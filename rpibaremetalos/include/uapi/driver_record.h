// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What a driver's file says about the driver.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//      [ signed-image header ][ record, to DRIVER_FILE_IMAGE_OFFSET ][ user image (user_image.h) ]
//
//  One signature covers all of it, so a driver's grants can't be altered, nor its image given another's.  The kernel
//      refuses a grant beyond what it keeps for the driver of that name.
//
//  A driver's record is userland/drivers/records/<name>.c:
//
//      DRIVER_RECORD = {DRIVER_RECORD_HEADER, .version_ = 1, .name_ = "hw-rng", .serves_ = {CHANNEL_NAME_HW_RNG}};
//
//  A driver that uses sc_Malloc() says how much in max_heap_: without it, it gets none.

#include <stdint.h>

#include "start_information.h"

#define DRIVER_RECORD_MAGIC         0x56524452  /* "RDRV" */
#define DRIVER_NAME_LENGTH          32          /* including the terminating NUL, as channel and device names are */

#define DRIVER_FILE_RECORD_OFFSET   0x80        /* SIGNED_IMAGE_HEADER_SIZE */
#define DRIVER_FILE_IMAGE_OFFSET    0x1000

#define DRIVER_RECORD_MAX_DEVICES   4
#define DRIVER_RECORD_MAX_SERVES    2
#define DRIVER_RECORD_MAX_CALLS     8

#define DRIVER_RECORD_FIELDS_SIZE   (16 + DRIVER_NAME_LENGTH * (1 + DRIVER_RECORD_MAX_DEVICES + DRIVER_RECORD_MAX_SERVES + DRIVER_RECORD_MAX_CALLS) + 8 + 4 + 4)

typedef struct DriverRecord
{
    uint32_t magic_;
    uint32_t version_;      //  the driver's own: the kernel refuses one below its minimum
    uint32_t abi_version_;
    uint32_t reserved_;
    char name_[DRIVER_NAME_LENGTH];

    //  Names, the unused ones empty.  A device's name on another board than this one is ignored.

    char devices_[DRIVER_RECORD_MAX_DEVICES][DRIVER_NAME_LENGTH];
    char serves_[DRIVER_RECORD_MAX_SERVES][DRIVER_NAME_LENGTH];
    char calls_[DRIVER_RECORD_MAX_CALLS][DRIVER_NAME_LENGTH];

    uint64_t max_heap_;     //  bytes, a whole number of pages

    //  Of what it passes on in a swap that its clients would miss (driver_swap.h), 0 for nothing.  A driver isn't swapped for one
    //      with another layout, unless the operator gives up its state.

    uint32_t state_layout_;

    uint32_t system_;       //  SYSTEM_* rights (management.h)

    //  Zero, or the kernel refuses the file: a field added here means nothing to an older kernel.

    uint8_t reserved_fields_[DRIVER_FILE_IMAGE_OFFSET - DRIVER_FILE_RECORD_OFFSET - DRIVER_RECORD_FIELDS_SIZE];
} DriverRecord;

#ifdef __cplusplus
static_assert(sizeof(DriverRecord) == DRIVER_FILE_IMAGE_OFFSET - DRIVER_FILE_RECORD_OFFSET, "the record reaches the image");
#else
_Static_assert(sizeof(DriverRecord) == DRIVER_FILE_IMAGE_OFFSET - DRIVER_FILE_RECORD_OFFSET, "the record reaches the image");
#endif

#define DRIVER_RECORD               const DriverRecord driver_record __attribute__((section(".driver_record"), used))
#define DRIVER_RECORD_HEADER        .magic_ = DRIVER_RECORD_MAGIC, .abi_version_ = USER_ABI_VERSION
