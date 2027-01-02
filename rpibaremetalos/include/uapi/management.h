// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the command line asks of the kernel itself, but for its state, which inspection.h describes.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//  A program has the rights its record names (PROGRAM_ENTRY_SYSTEM in program_record.h), as far as the kernel allows them.  Without the
//      right a call returns SYS_NOT_PERMITTED.
//
//  No call here waits, but for MANAGEMENT_UPDATE_HYPERVISOR and for a driver or service to answer.  The kernel sets a bit in the program's event word instead (channels.h), and the program looks again:
//
//      while ((count = sc_ConsoleRead(text, sizeof(text))) == 0) { sc_EventWait(CHANNEL_WAIT_FOREVER, &events); }
//
//  The bits are above every CHANNEL_EVENT_BIT.

#include <stdint.h>

#include "network.h"
#include "wifi.h"

#define SYSTEM_NAME_POWER               "power"         /* sc_Manage: halt and reboot */
#define SYSTEM_NAME_PROGRAMS            "programs"      /* sc_Manage: load, start, stop and swap drivers and services */
#define SYSTEM_NAME_UPDATE              "update"        /* sc_Manage: replace the hypervisor */
#define SYSTEM_NAME_NETWORK             "network"       /* sc_Manage: configure interfaces, trace their frames, and join WiFi networks */
#define SYSTEM_NAME_MODULES             "modules"       /* sc_Manage: run the kernel's own tests */
#define SYSTEM_NAME_CONSOLE_INPUT       "console-input" /* sc_ConsoleRead */
#define SYSTEM_NAME_INSPECT             "inspect"       /* sc_Inspect and sc_FindProcess */

#define EVENT_HAND_OVER                 (1ULL << 63)    /* call sc_ProgramHandOver (program_swap.h) */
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
#define MANAGEMENT_REFUSED              -9
#define MANAGEMENT_EXISTS               -10
#define MANAGEMENT_NO_DEVICE            -11

#define MANAGEMENT_HALT                 1
#define MANAGEMENT_REBOOT               2

//  The tests that the kernel has, one at a time; a release has none.  Their output goes to the console.  One runs on if the program
//      exits, and MANAGEMENT_COMMAND_RUNNING tells its successor: 1 while there is one, else 0.  EVENT_COMMAND_FINISHED goes to
//      the program that started it, or asked last.

#define MANAGEMENT_START_COMMAND        3       /* its text, as typed, not NUL terminated */
#define MANAGEMENT_COMMAND_RUNNING      4

#define MANAGEMENT_COMMAND_MAX          1024

//  Asks for the swap of a driver or service (program_swap.h).  Its ProgramInformation (inspection.h) counts how it ends.

#define MANAGEMENT_SWAP_PROGRAM         5       /* a ManagementSwap */

typedef struct ManagementSwap
{
    char program_[32];
    uint32_t drop_state_;               /* 1: its clients lose what it keeps for them */
    uint32_t reserved_;
} ManagementSwap;

//  Takes in a driver or service whose file was copied to the card after the start, and starts it: /drivers/<name>.drv or /services/<name>.svc, with '_'
//      for each '-' of its name.  At the next start of the system it is found there.  Waits for the file to be read.
//
//  MANAGEMENT_REFUSED says why in reason_.  MANAGEMENT_NO_DEVICE: it was taken in, but this board lacks its device.  MANAGEMENT_EXISTS: swap it instead.

#define MANAGEMENT_LOAD_PROGRAM         11      /* a ManagementLoad */

typedef struct ManagementLoad
{
    char program_[32];
    uint32_t kind_;                     /* PROGRAM_KIND_* (program_record.h) */
    uint32_t reserved_;
    char reason_[128];                  /* the kernel's */
} ManagementLoad;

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

//  Tells the network service what an interface is to do.  The kernel keeps it, for each service that starts after this one.  IPv6
//      without an identifier secret gets the board's own.
//
//  MANAGEMENT_SUCCESS, or the service's NETWORK_* (network.h) negated, so above 0.  MANAGEMENT_NOT_RUNNING: there is no service, but
//      the settings are kept.  MANAGEMENT_NOT_FOUND: what is to be turned off is off.

#define MANAGEMENT_CONFIGURE_NETWORK    7       /* a ManagementNetwork */

//  Keeps the next frames of an interface, for INSPECT_TRACED_FRAMES.  Results as above.

#define MANAGEMENT_TRACE_NETWORK        8       /* a ManagementNetwork, its configuration unused */

typedef struct ManagementNetwork
{
    char interface_[NETWORK_INTERFACE_NAME_LENGTH];
    NetworkConfiguration configuration_;
} ManagementNetwork;

//  MANAGEMENT_NOT_FOUND on a board without a WiFi chip.
//
//  A scan, a join and a leave go on after the call, one at a time, with MANAGEMENT_BUSY for another.  EVENT_COMMAND_FINISHED tells of
//      the end, and INSPECT_WIFI_RESULT (inspection.h) how it went.

#define MANAGEMENT_WIFI                 9       /* a ManagementWiFi */

#define WIFI_ACTION_START               1       /* the chip's driver, which gets its firmware then: country_, or empty for its default */
#define WIFI_ACTION_STOP                2
#define WIFI_ACTION_SCAN                3       /* also asks for ssid_ by name, if there is one, which finds a hidden network */
#define WIFI_ACTION_JOIN                4       /* ssid_, passphrase_, and band_ if it may use no other */
#define WIFI_ACTION_LEAVE               5       /* and forgets the network */
#define WIFI_ACTION_PREFER_BAND         6       /* band_, for joins that name none, or 0 */

typedef struct ManagementWiFi
{
    uint32_t action_;
    uint32_t band_;                     /* WIFI_BAND_* */
    uint32_t ssid_length_;
    uint32_t passphrase_length_;
    char country_[WIFI_COUNTRY_LENGTH]; /* two capital letters */
    char ssid_[WIFI_SSID_LENGTH];
    char passphrase_[WIFI_PASSPHRASE_LENGTH];
} ManagementWiFi;

//  Has a driver or service started, stopped or killed (services/program_manager.h), for the tests; not in a release.  One that is killed starts again.  Its
//      ProgramInformation (inspection.h) tells when that has happened, as the call doesn't wait for it.

#define MANAGEMENT_PROGRAM              10      /* a ManagementProgram */

#define PROGRAM_ACTION_START            1
#define PROGRAM_ACTION_STOP             2
#define PROGRAM_ACTION_RESTART          3

typedef struct ManagementProgram
{
    char program_[32];
    uint32_t action_;
    uint32_t reserved_;
} ManagementProgram;
