// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The filesystem channel: files on the SD card's FAT32 volumes.  Part of the user ABI (include/uapi): plain C, also included
//      by the kernel.
//
//  A request is a FilesystemRequest, the reply a FilesystemReply.  Volumes are numbered from 0, the one the board boots
//      from.  A path is absolute, with '/' between names, FILESYSTEM_PATH_MAX characters at most, and not NUL terminated.
//
//  A file is open for the client that opened it, until it closes the file or exits.  When the service restarts its files are
//      gone: a handle from before gives FILESYSTEM_STALE_HANDLE, never another's file, and the client opens the file again.
//
//  Read only, for now.

#include <stdint.h>

#include "channels.h"

#define CHANNEL_NAME_FILESYSTEM         "filesystem"

#define FILESYSTEM_DATA_SIZE            0x10000
#define FILESYSTEM_PATH_MAX             1024
#define FILESYSTEM_NAME_LENGTH          256         /* including the terminating NUL */
#define FILESYSTEM_BOOT_VOLUME          0

#define FILESYSTEM_VOLUME               1       /* volume -> its name, in the data area */
#define FILESYSTEM_OPEN                 2       /* volume, path -> handle, size */
#define FILESYSTEM_READ                 3       /* handle, offset, length -> the bytes, in the data area; fewer at the file's end */
#define FILESYSTEM_CLOSE                4       /* handle */
#define FILESYSTEM_LIST                 5       /* volume, path, offset -> the directory's entries from the offset-th, as FilesystemEntry in the data area */

typedef struct FilesystemRequest
{
    uint32_t operation;
    uint32_t volume;
    uint64_t handle;
    uint64_t offset;
    uint32_t length;                    /* at most FILESYSTEM_DATA_SIZE */
    uint32_t path_length;
    char path[FILESYSTEM_PATH_MAX];
} FilesystemRequest;

#define FILESYSTEM_SUCCESS              0
#define FILESYSTEM_BAD_REQUEST          -1
#define FILESYSTEM_NO_SUCH_VOLUME       -2
#define FILESYSTEM_NOT_FOUND            -3
#define FILESYSTEM_BAD_HANDLE           -4      /* not a file the client has open */
#define FILESYSTEM_STALE_HANDLE         -5      /* from before the service restarted */
#define FILESYSTEM_TOO_MANY_FILES       -6
#define FILESYSTEM_IO_FAILED            -7
#define FILESYSTEM_BAD_PATH             -8
#define FILESYSTEM_BUSY                 -9      /* open elsewhere, in a way that excludes this */
#define FILESYSTEM_FAILED               -10

typedef struct FilesystemReply
{
    int32_t result;
    uint32_t length;                    /* bytes in the data area */
    uint64_t handle;
    uint64_t size;
} FilesystemReply;

#define FILESYSTEM_ENTRY_DIRECTORY      1
#define FILESYSTEM_ENTRY_FILE           2

//  A listing ends with a reply of no entries.  Entries added or removed between two calls may be missed or given twice.

typedef struct FilesystemEntry
{
    uint32_t type;
    uint32_t attributes;                /* FAT's */
    uint64_t size;
    char name[FILESYSTEM_NAME_LENGTH];
} FilesystemEntry;
