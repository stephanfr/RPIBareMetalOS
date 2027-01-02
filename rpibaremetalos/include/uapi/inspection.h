// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The kernel's own state, for a program with `system inspect` in its record (management.h).  Part of the user ABI (include/uapi):
//      plain C, also included by the kernel.
//
//  sc_Inspect(subject, first, reply, length) fills 'reply' with a subject's entries from the first-th on, and returns how many
//      it wrote: 0 at the end.  A call gives at most INSPECTION_REPLY_MAX bytes, so a long list takes several, and what comes or
//      goes between two may be missed or given twice.
//
//      TaskInformation tasks[8];
//      for (uint64_t first = 0; (count = sc_Inspect(INSPECT_TASKS, first, tasks, sizeof(tasks))) > 0; first += count) { ... }
//
//  Text is NUL terminated, and cut if it is too long.  States are given as text, for people: no program should act on them.

#include <stdint.h>

#include "wifi.h"

#define INSPECTION_REPLY_MAX            0x10000

#define INSPECT_SYSTEM                  1       /* one SystemInformation */
#define INSPECT_TASKS                   2       /* TaskInformation */
#define INSPECT_PROGRAMS                3       /* ProgramInformation */
#define INSPECT_STATISTICS              4       /* StatisticInformation */
#define INSPECT_DEVICE_TREE             5       /* the firmware's, a flattened device tree: here an entry is a byte */
#define INSPECT_TRACED_FRAMES           6       /* TracedFrameInformation, of every interface; MANAGEMENT_NOT_RUNNING without a network service */
#define INSPECT_WIFI                    7       /* one WiFiInformation, or none on a board without a chip */
#define INSPECT_WIFI_DRIVER             8       /* one WiFiStatusReply (wifi.h), asked of the driver; MANAGEMENT_NOT_RUNNING if it gave none */
#define INSPECT_WIFI_RESULT             9       /* one WiFiResult */
#define INSPECT_WIFI_NETWORKS           10      /* WiFiScanEntry (wifi.h), of the last scan asked for, strongest first */
#define INSPECT_GRANTS                  11      /* GrantInformation, of every driver and service that runs, each one's together */

#define INSPECTION_REGIONS              5
#define INSPECTION_CORES                4

typedef struct MemoryRegionInformation
{
    char name_[32];
    uint64_t start_;                    /* the kernel's virtual addresses */
    uint64_t end_;
} MemoryRegionInformation;

typedef struct SystemInformation
{
    char board_[32];
    char host_[16];
    char board_revision_text_[128];
    char mac_address_[24];
    char console_[32];
    uint64_t board_serial_number_;
    uint32_t board_model_;
    uint32_t board_revision_;

    uint32_t kernel_exception_level_;
    uint32_t psci_version_;
    int32_t supervisor_version_;        /* not above 0: it isn't this system's */
    uint32_t supervisor_can_reset_;
    uint64_t supervisor_power_base_;

    uint32_t hypervisor_major_;
    uint32_t hypervisor_minor_;
    uint32_t hypervisor_abi_major_;
    uint32_t hypervisor_abi_minor_;

    uint64_t counter_frequency_;
    uint64_t uptime_us_;

    uint64_t memory_base_;
    uint64_t free_pages_;
    uint64_t pages_;
    uint64_t videocore_base_;           /* as the mailbox gives it: its reservation */
    uint64_t videocore_size_;
    uint64_t videocore_aperture_base_;  /* as the command line gives it: all it can address.  A size of 0 if it doesn't */
    uint64_t videocore_aperture_size_;
    MemoryRegionInformation regions_[INSPECTION_REGIONS];

    uint32_t cores_;
    uint32_t has_usb_;                  /* 1: a USB controller that this system drives */
    char core_states_[INSPECTION_CORES][32];

    uint64_t device_tree_address_;      /* physical, where the firmware put it */
    uint64_t device_tree_size_;         /* 0 if there is none */
    char device_tree_status_[64];

    char command_line_[2048];
} SystemInformation;

#define TASK_INFORMATION_EXITED         1       /* flags_: it has exited, and is not yet released */

typedef struct TaskInformation
{
    char id_[40];
    char name_[64];
    char state_[24];
    char waits_for_[16];                /* empty if it doesn't wait */
    uint64_t runtime_us_;
    uint64_t timeslices_;
    uint32_t core_;
    uint32_t flags_;
} TaskInformation;

typedef struct ProgramInformation
{
    char name_[32];
    char state_[24];
    char last_swap_failure_[128];
    uint32_t process_id_;               /* 0 unless it runs */
    uint32_t version_;
    uint32_t starts_;
    uint32_t exits_;
    uint32_t kills_;
    uint32_t swaps_;
    uint32_t failed_swaps_;
    uint32_t rollbacks_;
    uint32_t last_restart_delay_ms_;
    uint32_t kind_;                     /* PROGRAM_KIND_* (program_record.h) */
} ProgramInformation;

//  What a program may use, an entry for each line of its record (program_record.h).

#define GRANT_INFORMATION_PROGRAM       0       /* type_, of the first: the process itself, with no name_ */

typedef struct GrantInformation
{
    char program_[32];
    char name_[32];
    char attributes_[128];              /* as in the record's text, or empty; "..." at the end of one that is cut off */
    uint32_t process_id_;
    uint32_t type_;                     /* PROGRAM_ENTRY_* */
    uint64_t max_heap_;                 /* bytes, in the first */
} GrantInformation;

#define STATISTIC_INFORMATION_VALUE     1       /* flags_: value_ is one */
#define STATISTIC_INFORMATION_ELEMENT   2       /* one of an array's elements, which each have an entry */

typedef struct StatisticInformation
{
    int64_t value_;
    uint32_t process_id_;               /* 0: the kernel's */
    uint32_t id_;
    uint32_t index_;
    uint32_t flags_;
    char kind_[16];
    char group_[32];
    char name_[40];
} StatisticInformation;

typedef struct TracedFrameInformation
{
    char interface_[16];
    char text_[320];
} TracedFrameInformation;

#define WIFI_LOAD_IDLE                  0       /* no driver has asked for firmware since the start, or since its driver went */
#define WIFI_LOAD_LOADING               1
#define WIFI_LOAD_RUNNING               2
#define WIFI_LOAD_FAILED                3
#define WIFI_LOAD_NO_FIRMWARE           4       /* a file is missing or unreadable */

typedef struct WiFiInformation
{
    char pins_[64];
    uint32_t served_;                   /* the chip has answered its driver */
    uint32_t busy_;                     /* a scan, join or leave asked for hasn't ended (management.h) */
    uint32_t load_state_;               /* WIFI_LOAD_* */
    uint32_t loads_;                    /* started since the start */
    uint32_t load_ms_;                  /* the last one's time */
    uint32_t clm_loaded_;
    int32_t load_error_;                /* the driver's WIFI_*, or the CHANNEL_* of the call to it */
    uint32_t load_detail_;
    char load_file_[64];                /* the one that was missing or failed, if any */
    char load_problem_[64];

    uint32_t preferred_band_;           /* WIFI_BAND_*, or 0 */
    uint32_t wanted_;                   /* 1: there is a network to join again whenever the link is lost: */
    uint32_t wanted_band_;              /* the only one its joins take, or 0 */
    uint32_t failures_;                 /* joins that failed in a row */
    uint64_t retry_in_ms_;              /* until the next, or 0 if none is due */
    char wanted_ssid_[WIFI_SSID_LENGTH + 4];    /* printable */
} WiFiInformation;

typedef struct WiFiResult
{
    uint32_t action_;                   /* the last WIFI_ACTION_SCAN, JOIN or LEAVE that ended (management.h), or 0 */
    uint32_t done_;                     /* 1: it did what it was to */
    char problem_[96];                  /* else why not */
    int32_t error_;                     /* the driver's WIFI_*, or the CHANNEL_* of the call to it, or 0 */
    uint32_t detail_;
    uint64_t elapsed_ms_;

    uint32_t scan_outcome_;             /* of a scan: WIFI_SCAN_* */
    int32_t scan_status_;               /* the firmware's */
    uint32_t scan_reports_;             /* duplicates included */
    uint32_t scan_dropped_;

    WiFiScanEntry network_;             /* of a join: the network found, */
    WiFiLinkPost link_;                 /* and the driver's word on how it went, if it gave one */
} WiFiResult;
