// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The filesystem channel: files on the SD card's FAT32 volumes.  Part of the user ABI (include/uapi): plain C, also included
//      by the kernel.
//
//  A request is a FilesystemRequest, the reply a FilesystemReply.  Volumes are numbered from 0, the one the board boots
//      from.  A path is absolute, with '/' between names and no '.' or '..', FILESYSTEM_PATH_MAX characters at most, and not NUL terminated.
//
//  A file is open for the client that opened it, until it closes the file or exits.  It stays open
//      when the service is swapped, but not when it restarts: a handle from before then gives FILESYSTEM_STALE_HANDLE, never
//      another's file, and the client opens the file again.  So may a handle after a swap, if the new service can't open its file.
//
//  A file opened with a flag is open to nobody else, and an open file can't be deleted or renamed: FILESYSTEM_BUSY.  Every change is
//      on the card when its reply comes.  A call that ends without one, as its server exited, may have made its change or part of it.

//  What a program may do with the files is in its record, on its lines for this channel (program_record.h); a line without a path gives
//      nothing.  Anything else is FILESYSTEM_NOT_PERMITTED, whether or not it exists.  A file stays open with what it was opened for.
//
//      channel filesystem read write path /data open-files 8

#include <stdint.h>

#include "channels.h"

#define CHANNEL_NAME_FILESYSTEM         "filesystem"

#define FILESYSTEM_DATA_SIZE            0x10000
#define FILESYSTEM_PATH_MAX             1024
#define FILESYSTEM_NAME_LENGTH          256         /* including the terminating NUL */
#define FILESYSTEM_BOOT_VOLUME          0

#define FILESYSTEM_SCOPE_PATH           "path"          /* a folder, with all in it: not the right to delete or rename the folder itself */
#define FILESYSTEM_SCOPE_VOLUME         "volume"        /* that the path is on; without it, the boot volume */
#define FILESYSTEM_SCOPE_READ           "read"
#define FILESYSTEM_SCOPE_WRITE          "write"         /* to create, change, rename and delete; and to read */
#define FILESYSTEM_SCOPE_OPEN_FILES     "open-files"    /* how many the client may have open when it opens another: at most the service's own limit */

//  What the system starts from, which a path doesn't include by itself: everything directly in the boot volume's root, and all in
//      its folders drivers, services, apps, modules, firmware and overlays.  The root's own listing needs only the path, and names them.

#define FILESYSTEM_SCOPE_SYSTEM_FILES   "system-files"

#define FILESYSTEM_UNDERSTANDS          "read write path volume open-files system-files"

#define FILESYSTEM_VOLUME               1       /* volume -> its name, in the data area */
#define FILESYSTEM_OPEN                 2       /* volume, path, flags -> handle, size */
#define FILESYSTEM_READ                 3       /* handle, offset, length -> the bytes, in the data area; fewer at the file's end */
#define FILESYSTEM_CLOSE                4       /* handle */
#define FILESYSTEM_LIST                 5       /* volume, path, offset -> the directory's entries from the offset-th, as FilesystemEntry in the data area */
#define FILESYSTEM_WRITE                6       /* handle, offset, length, the bytes in the data area -> size; an offset past the end is refused */
#define FILESYSTEM_CREATE_DIRECTORY     7       /* volume, path */
#define FILESYSTEM_DELETE_FILE          8       /* volume, path */
#define FILESYSTEM_DELETE_DIRECTORY     9       /* volume, path; only an empty one */
#define FILESYSTEM_RENAME_FILE          10      /* volume, path, new name; it stays in its directory */
#define FILESYSTEM_RENAME_DIRECTORY     11

#define FILESYSTEM_OPEN_WRITE           1       /* flags; without it a file is open for reading only */
#define FILESYSTEM_OPEN_CREATE          2       /* if there is no such file */
#define FILESYSTEM_OPEN_FLAGS           (FILESYSTEM_OPEN_WRITE | FILESYSTEM_OPEN_CREATE)

typedef struct FilesystemRequest
{
    uint32_t operation;
    uint32_t volume;
    uint64_t handle;
    uint64_t offset;
    uint32_t length;                    /* at most FILESYSTEM_DATA_SIZE */
    uint32_t path_length;
    uint32_t new_name_length;           /* the new name follows the path in path[], which holds both */
    uint32_t flags;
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
#define FILESYSTEM_ALREADY_EXISTS       -11
#define FILESYSTEM_NOT_EMPTY            -12
#define FILESYSTEM_READ_ONLY            -13     /* the file's attribute, or a handle opened for reading */
#define FILESYSTEM_FULL                 -14     /* the volume, or the file at FAT32's 4 GB */
#define FILESYSTEM_NOT_PERMITTED        -15     /* not in the client's record */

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
