// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the command line asks of the kernel itself.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//  A program has the rights its driver record names in system_ (driver_record.h), as far as the kernel allows them.  Without the
//      right a call returns SYS_NOT_PERMITTED.
//
//  No call here waits.  The kernel sets a bit in the program's event word instead (channels.h), and the program looks again:
//
//      while ((count = sc_ConsoleRead(text, sizeof(text))) == 0) { sc_EventWait(CHANNEL_WAIT_FOREVER, &events); }
//
//  The bits are above every CHANNEL_EVENT_BIT.

#define SYSTEM_CONTROL                  1       /* sc_Manage's operations */
#define SYSTEM_CONSOLE_INPUT            2       /* sc_ConsoleRead */
#define SYSTEM_RIGHTS                   (SYSTEM_CONTROL | SYSTEM_CONSOLE_INPUT)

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

#define MANAGEMENT_HALT                 1
#define MANAGEMENT_REBOOT               2

//  The commands that the kernel still runs, one at a time.  Their output goes to the console.  A command runs on if the program
//      exits, and MANAGEMENT_COMMAND_RUNNING tells its successor: 1 while there is one, else 0.  EVENT_COMMAND_FINISHED goes to
//      the program that started it, or asked last.

#define MANAGEMENT_START_COMMAND        3       /* the command's text, not NUL terminated */
#define MANAGEMENT_COMMAND_RUNNING      4

#define MANAGEMENT_COMMAND_MAX          1024
