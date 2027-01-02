// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the file of a signed program says about it.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//      [ signed-image header ][ record, to PROGRAM_FILE_IMAGE_OFFSET ][ user image (user_image.h) ]
//
//  One signature covers all of it, so a program's grants can't be altered, nor its image given another's.  The kernel keeps the most that
//      each of the system's own programs may ask for, and the channels and devices that are theirs alone.  Any other driver or service is known by its file only,
//      which is /drivers/<name>.drv or /services/<name>.svc, with '_' for each '-' of its name.
//
//  The build makes the record from a text file, userland/drivers/records/<name>.record or userland/services/records/<name>.record
//      (userland/tools/program_record.py, which reads the numbers it needs from this header).
//
//  After the fixed fields come the entries, one after another and not aligned.  Each is one grant:
//
//      ProgramRecordEntry  [ attribute ]...            what may be used
//      ProgramRecordAttribute  [ value ]               within which limits
//
//  Entries only allow.  Several for one channel are separate scopes: a request is allowed if one of them allows all of it.
//
//  Whatever isn't understood is refused, as it may be a limit.  The kernel refuses the file for a type of entry or a name it doesn't know,
//      and for an attribute of anything but a channel or a server.  A channel's attributes are for its server, but for the kernel's own below: as long
//      as the server doesn't understand one that a client has, it gets no request of that client's (CHANNEL_NOT_PERMITTED).

#include <stdint.h>

#include "start_information.h"

#define PROGRAM_RECORD_MAGIC        0x56524452  /* "RDRV" */
#define PROGRAM_NAME_LENGTH         32          /* including the terminating NUL, as channel and device names are */

#define PROGRAM_FILE_RECORD_OFFSET  0x80        /* SIGNED_IMAGE_HEADER_SIZE */
#define PROGRAM_FILE_IMAGE_OFFSET   0x1000

#define PROGRAM_KIND_DRIVER         1
#define PROGRAM_KIND_SERVICE        2
#define PROGRAM_KIND_APPLICATION    3

#define PROGRAM_ENTRY_DEVICE        1           /* a driver's only */
#define PROGRAM_ENTRY_SERVE         2           /* being the channel's server: not an application's */
#define PROGRAM_ENTRY_CHANNEL       3           /* calling it */
#define PROGRAM_ENTRY_SYSTEM        4           /* a SYSTEM_NAME_* (management.h): not a driver's */
#define PROGRAM_ENTRY_RUN           5           /* a PROGRAM_RUN_*: not an application's */

//  How the program is run, which gives it no right.  The kernel has its own answer for the system's own programs.

#define PROGRAM_RUN_AT_BOOT         "at-boot"       /* else when it is asked for: `driver load NAME` */
#define PROGRAM_RUN_BACKGROUND      "background"    /* nothing waits for it, so it gives way to what is waited for */

#define PROGRAM_VALUE_NONE          0
#define PROGRAM_VALUE_NUMBER        1           /* 8 bytes */
#define PROGRAM_VALUE_TEXT          2           /* printable ASCII, at least one character and no NUL */

#define PROGRAM_ATTRIBUTE_NAME_LENGTH   16      /* including the terminating NUL */

//  The kernel's own, of a PROGRAM_ENTRY_CHANNEL, and without a value.  A line with 'rings' has no others but these: a server sees
//      no request for what goes through its rings, so it could enforce nothing there.

#define PROGRAM_ATTRIBUTE_RINGS             "rings"             /* sc_ChannelMapRings, and signalling the server */
#define PROGRAM_ATTRIBUTE_RESTART_SERVER    "restart-server"    /* sc_ServerRestart */

//  Of a PROGRAM_ENTRY_SERVE: the attributes that the server enforces on its clients, as a text with a space between each two.

#define PROGRAM_ATTRIBUTE_UNDERSTANDS       "understands"

//  Of the same, for a channel that isn't the system's: the size of its data area (channels.h), a whole number of pages, which is 0 without this.  Or
//      PROGRAM_ATTRIBUTE_RINGS, for one that holds packet rings (packet_ring.h), whose size is known.  The channel keeps what it was first
//      registered with until the next boot, and a file that says something else is refused.

#define PROGRAM_ATTRIBUTE_DATA_SIZE         "data-size"

#define PROGRAM_RECORD_MAX_ENTRIES  64
#define PROGRAM_RECORD_FIXED_SIZE   64
#define PROGRAM_RECORD_ENTRIES_SIZE (PROGRAM_FILE_IMAGE_OFFSET - PROGRAM_FILE_RECORD_OFFSET - PROGRAM_RECORD_FIXED_SIZE)

//  Little-endian, and every name padded with NULs.

typedef struct ProgramRecord
{
    uint32_t magic_;
    uint32_t version_;      //  the program's own: the kernel refuses one below its minimum
    uint32_t abi_version_;
    uint32_t kind_;         //  PROGRAM_KIND_*
    char name_[PROGRAM_NAME_LENGTH];

    uint64_t max_heap_;     //  for sc_Malloc(): bytes, a whole number of pages.  0 in a driver's.

    //  Of what it passes on in a swap that its clients would miss (program_swap.h), 0 for nothing.  A program isn't swapped for one
    //      with another layout, unless the operator gives up its state.

    uint32_t state_layout_;

    uint32_t entries_size_; //  bytes used of entries_: the rest is zero
    uint8_t entries_[PROGRAM_RECORD_ENTRIES_SIZE];
} ProgramRecord;

typedef struct ProgramRecordEntry
{
    uint16_t type_;         //  PROGRAM_ENTRY_*
    uint16_t length_;       //  of all of it, its attributes included
    char name_[PROGRAM_NAME_LENGTH];
} ProgramRecordEntry;

typedef struct ProgramRecordAttribute
{
    char name_[PROGRAM_ATTRIBUTE_NAME_LENGTH];
    uint16_t value_type_;   //  PROGRAM_VALUE_*
    uint16_t value_length_;
} ProgramRecordAttribute;

#ifdef __cplusplus
static_assert(sizeof(ProgramRecord) == PROGRAM_FILE_IMAGE_OFFSET - PROGRAM_FILE_RECORD_OFFSET, "the record reaches the image");
static_assert((sizeof(ProgramRecordEntry) == 36) && (sizeof(ProgramRecordAttribute) == 20), "no padding");
#else
_Static_assert(sizeof(ProgramRecord) == PROGRAM_FILE_IMAGE_OFFSET - PROGRAM_FILE_RECORD_OFFSET, "the record reaches the image");
_Static_assert((sizeof(ProgramRecordEntry) == 36) && (sizeof(ProgramRecordAttribute) == 20), "no padding");
#endif
