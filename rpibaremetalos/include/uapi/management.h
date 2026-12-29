// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the command line asks of the kernel itself, but for its state, which inspection.h describes.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//  A program has the rights its driver record names in system_ (driver_record.h), as far as the kernel allows them.  Without the
//      right a call returns SYS_NOT_PERMITTED.
//
//  No call here waits, but for MANAGEMENT_UPDATE_HYPERVISOR.  The kernel sets a bit in the program's event word instead (channels.h), and the program looks again:
//
//      while ((count = sc_ConsoleRead(text, sizeof(text))) == 0) { sc_EventWait(CHANNEL_WAIT_FOREVER, &events); }
//
//  The bits are above every CHANNEL_EVENT_BIT.

#include <stdint.h>

#define SYSTEM_CONTROL                  1       /* sc_Manage's operations */
#define SYSTEM_CONSOLE_INPUT            2       /* sc_ConsoleRead */
#define SYSTEM_INSPECT                  4       /* sc_Inspect */
#define SYSTEM_RIGHTS                   (SYSTEM_CONTROL | SYSTEM_CONSOLE_INPUT | SYSTEM_INSPECT)

#define EVENT_HAND_OVER                 (1ULL << 63)    /* call sc_DriverHandOver (driver_swap.h) */
#define EVENT_CONSOLE_INPUT             (1ULL << 62)
#define EVENT_COMMAND_FINISHED          (1ULL << 61)

//  sc_ConsoleRead(buffer, length) takes what has been typed, as it was typed, and returns how many bytes that is, at most
//      CONSOLE_READ_MAX.  Once it has returned 0, more input raises EVENT_CONSOLE_INPUT.  With CONSOLE_READ_AGAIN it won't, as the
//      console's driver is down: the program reads again after a short wait.
//
//  sc_Manage(operation, request, length) returns MANAGEMENT_SUCCESS or what the operation gives.

#define CONSOLE_READ_MAX                256

#define MANAGEMENT_SUCCESS              0
#define MANAGEMENT_BAD_REQUEST          -2
#define MANAGEMENT_BAD_ADDRESS          -3
#define MANAGEMENT_BUSY                 -4      /* a command is running */
#define CONSOLE_READ_AGAIN              -5
#define MANAGEMENT_NOT_FOUND            -6
#define MANAGEMENT_NOT_RUNNING          -7
#define MANAGEMENT_NO_MEMORY            -8

#define MANAGEMENT_HALT                 1
#define MANAGEMENT_REBOOT               2

//  The commands that the kernel still runs, one at a time.  Their output goes to the console.  A command runs on if the program
//      exits, and MANAGEMENT_COMMAND_RUNNING tells its successor: 1 while there is one, else 0.  EVENT_COMMAND_FINISHED goes to
//      the program that started it, or asked last.

#define MANAGEMENT_START_COMMAND        3       /* the command's text, not NUL terminated */
#define MANAGEMENT_COMMAND_RUNNING      4

#define MANAGEMENT_COMMAND_MAX          1024

//  Asks for a driver's swap (driver_swap.h).  Its DriverInformation (inspection.h) counts how it ends.

#define MANAGEMENT_SWAP_DRIVER          5       /* a ManagementSwap */

typedef struct ManagementSwap
{
    char driver_[32];
    uint32_t drop_state_;               /* 1: its clients lose what it keeps for them */
    uint32_t reserved_;
} ManagementSwap;

//  Replaces the running hypervisor with the signed image given, at most HYPERVISOR_UPDATE_MAX bytes, and returns when that has
//      succeeded or failed: MANAGEMENT_SUCCESS, or why not.  Input typed meanwhile can be lost.

#define MANAGEMENT_UPDATE_HYPERVISOR    6

#define HYPERVISOR_UPDATE_MAX           0x1F000

#define HYPERVISOR_UPDATE_BUSY                  1       /* another update is running */
#define HYPERVISOR_UPDATE_NOT_SUPPORTED         2       /* by the running hypervisor */
#define HYPERVISOR_UPDATE_IMAGE_REJECTED        3
#define HYPERVISOR_UPDATE_SIGNATURE_REJECTED    4
#define HYPERVISOR_UPDATE_VERSION_TOO_OLD       5
#define HYPERVISOR_UPDATE_FORK_FAILED           6
#define HYPERVISOR_UPDATE_ABORTED               7       /* a core didn't join in time */
#define HYPERVISOR_UPDATE_INTERNAL_ERROR        8
