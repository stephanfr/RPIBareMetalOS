// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The system calls, as a user program sees them.  Part of the user ABI (include/uapi): plain C, also included by
//      assembler and by the kernel, and including nothing but other uapi headers and the compiler's own.  The
//      kernel-only calls are in task/system_calls.h.
//
//  w8 holds the system call number, x0..x3 the arguments, and svc #0 makes the call.

#define SYS_WRITE_NUMBER            0
#define SYS_MALLOC_NUMBER           1
#define SYS_CLONE_NUMBER            2                       /* kernel tasks only: SYS_NOT_PERMITTED from EL0 */
#define SYS_EXIT_NUMBER             3
#define SYS_YIELD_NUMBER            4
#define SYS_FIND_STATISTIC_NUMBER   5
#define SYS_READ_STATISTIC_NUMBER   6
#define SYS_FIND_PROCESS_NUMBER     7
#define SYS_SLEEP_NUMBER            8
#define SYS_DEVICE_OPEN_NUMBER      9
#define SYS_INTERRUPT_WAIT_NUMBER   10
#define SYS_INTERRUPT_ACK_NUMBER    11
#define SYS_CHANNEL_OPEN_NUMBER     12
#define SYS_CHANNEL_RECEIVE_NUMBER  13
#define SYS_CHANNEL_REPLY_NUMBER    14
#define SYS_CHANNEL_POST_NUMBER     15
#define SYS_INTERRUPT_ROUTE_NUMBER  16
#define SYS_DEVICE_TRANSFER_NUMBER  17
#define SYS_CHANNEL_CONNECT_NUMBER  18
#define SYS_CHANNEL_CALL_NUMBER     19
#define SYS_CHANNEL_RECEIVE_FROM_NUMBER 20
#define SYS_PROGRAM_TAKE_OVER_NUMBER 21
#define SYS_PROGRAM_HAND_OVER_NUMBER 22
#define SYS_SERVER_RESTART_NUMBER   23
#define SYS_PROGRAM_PASS_STATE_NUMBER 24
#define SYS_PROGRAM_TAKE_STATE_NUMBER 25

#define SYS_CHANNEL_NOTIFY_NUMBER   26
#define SYS_CHANNEL_MAP_RINGS_NUMBER 27
#define SYS_EVENT_WAIT_NUMBER       28
#define SYS_PROGRAM_PASS_MORE_STATE_NUMBER 29

#define SYS_CONSOLE_READ_NUMBER     30
#define SYS_MANAGE_NUMBER           31
#define SYS_INSPECT_NUMBER          32

#define SYS_CHANNEL_CLIENT_GRANT_NUMBER 33

#define NUMBER_OF_SYSTEM_CALLS 34

#define SYS_NOT_PERMITTED           -1                      /* from any call: the program was given nothing that the call needs */

#ifndef __ASSEMBLER__

#include <stddef.h>
#include <stdint.h>

#include "channels.h"
#include "inspection.h"
#include "management.h"
#include "program_swap.h"
#include "user_devices.h"
#include "user_statistics.h"

#ifdef __cplusplus
extern "C"
{
#endif

    unsigned long sc_Malloc(unsigned long block_size);
    void sc_Exit(void);
    void sc_Yield(void);

    //  Blocks for at least the given time; 0 yields.

    void sc_Sleep(uint64_t microseconds);

    void sc_Write(const char * buf);

    //  The statistics calls: results and the record are described in user_statistics.h.

    int sc_FindStatistic(uint32_t process_id, const char *group, const char *name, UserStatisticRecord *record);
    int sc_ReadStatistic(uint32_t process_id, uint32_t id, UserStatisticRecord *record);

    int sc_FindProcess(const char *binary_path, uint32_t after_process_id, uint32_t *process_id);

    //  The device calls, for a driver: results and the MMIO rules are in user_devices.h.

    int sc_DeviceOpen(const char *name, uint32_t *handle, uint64_t *registers);
    int sc_InterruptWait(uint32_t handle, uint64_t timeout_microseconds);
    int sc_InterruptAck(uint32_t handle);
    int sc_InterruptRoute(uint32_t handle, uint32_t channel);
    int sc_DeviceTransfer(uint32_t handle, uint64_t offset, void *buffer, uint32_t words, uint32_t direction);

    //  The channel calls, for a driver: results and the memory's layout are in channels.h.

    int sc_ChannelOpen(const char *name, uint32_t *handle, uint64_t *page, uint64_t *data_size);
    int sc_ChannelReceive(uint32_t handle, uint64_t timeout_microseconds, uint64_t *data_length);
    int sc_ChannelReply(uint32_t handle, uint64_t length, uint64_t data_length);
    int sc_ChannelPost(uint32_t handle, const void *message, uint64_t length);
    int sc_ChannelReceiveFrom(uint32_t handle, uint64_t timeout_microseconds, ChannelRequest *request);
    int sc_ChannelClientGrant(uint32_t handle, uint32_t client, void *buffer, uint64_t capacity, uint64_t *length);

    //  The channel calls, for a client.

    int sc_ChannelConnect(const char *name, uint32_t *handle, uint64_t *data_size);
    int sc_ChannelCall(uint32_t handle, ChannelClientCall *call);
    int sc_ServerRestart(uint32_t handle);
    int sc_ChannelMapRings(uint32_t handle, uint64_t *data);
    int sc_EventWait(uint64_t timeout_microseconds, uint64_t *events);

    //  From a driver to a client, or from a client to the driver.

    int sc_ChannelNotify(uint32_t handle, uint32_t client);

    //  Replacing a running driver: see program_swap.h.

    int sc_ProgramTakeOver(void);
    int sc_ProgramHandOver(void);
    int sc_ProgramPassState(const void *state, uint64_t length);
    int sc_ProgramPassMoreState(const void *state, uint64_t length);
    int sc_ProgramTakeState(void *state, uint64_t capacity, uint64_t *length);

    //  For the command line: see management.h and inspection.h.

    int sc_ConsoleRead(char *buffer, uint64_t length);
    int sc_Manage(uint32_t operation, const void *request, uint64_t length);
    int sc_Inspect(uint32_t subject, uint64_t first, void *reply, uint64_t length);

#ifdef __cplusplus
}
#endif

#endif
