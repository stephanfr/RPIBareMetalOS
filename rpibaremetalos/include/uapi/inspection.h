// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The kernel's own state, for a program with the right SYSTEM_INSPECT (management.h).  Part of the user ABI (include/uapi):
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

#define INSPECTION_REPLY_MAX            0x10000

#define INSPECT_SYSTEM                  1       /* one SystemInformation */
#define INSPECT_TASKS                   2       /* TaskInformation */
#define INSPECT_DRIVERS                 3       /* DriverInformation */
#define INSPECT_STATISTICS              4       /* StatisticInformation */
#define INSPECT_DEVICE_TREE             5       /* the firmware's, a flattened device tree: here an entry is a byte */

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
    uint32_t reserved_;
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

typedef struct DriverInformation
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
    uint32_t reserved_;
} DriverInformation;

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
