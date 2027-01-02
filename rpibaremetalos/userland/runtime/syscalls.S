// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Deliberate copies of the sc_* stubs from kernel/src/asm/system_calls.S.
//
//  They are duplicated rather than shared because the KERNEL's copy must never be linked
//      into a user image: everything in src/ is built for the kernel's link address and
//      its includes, and a user binary that pulled any of it in would be linking kernel
//      code into EL0.  The ABI is the contract, not the file (see include/uapi/system_calls.h).

#include "system_calls.h"

    .section .text, "ax"

    .globl sc_Write
sc_Write:
    mov     w8, #SYS_WRITE_NUMBER
    svc     #0
    ret

    .globl sc_Malloc
sc_Malloc:
    mov     w8, #SYS_MALLOC_NUMBER
    svc     #0
    ret

    .globl sc_Exit
sc_Exit:
    mov     w8, #SYS_EXIT_NUMBER
    svc     #0
    ret

    .globl sc_Yield
sc_Yield:
    mov     w8, #SYS_YIELD_NUMBER
    svc     #0
    ret

    .globl sc_Sleep
sc_Sleep:
    mov     w8, #SYS_SLEEP_NUMBER
    svc     #0
    ret
    

    .globl sc_FindStatistic
sc_FindStatistic:
    mov     w8, #SYS_FIND_STATISTIC_NUMBER
    svc     #0
    ret

    .globl sc_ReadStatistic
sc_ReadStatistic:
    mov     w8, #SYS_READ_STATISTIC_NUMBER
    svc     #0
    ret

    .globl sc_FindProcess
sc_FindProcess:
    mov     w8, #SYS_FIND_PROCESS_NUMBER
    svc     #0
    ret

    .globl sc_DeviceOpen
sc_DeviceOpen:
    mov     w8, #SYS_DEVICE_OPEN_NUMBER
    svc     #0
    ret

    .globl sc_InterruptWait
sc_InterruptWait:
    mov     w8, #SYS_INTERRUPT_WAIT_NUMBER
    svc     #0
    ret

    .globl sc_InterruptAck
sc_InterruptAck:
    mov     w8, #SYS_INTERRUPT_ACK_NUMBER
    svc     #0
    ret

    .globl sc_ChannelOpen
sc_ChannelOpen:
    mov     w8, #SYS_CHANNEL_OPEN_NUMBER
    svc     #0
    ret

    .globl sc_ChannelReceive
sc_ChannelReceive:
    mov     w8, #SYS_CHANNEL_RECEIVE_NUMBER
    svc     #0
    ret

    .globl sc_ChannelReply
sc_ChannelReply:
    mov     w8, #SYS_CHANNEL_REPLY_NUMBER
    svc     #0
    ret

    .globl sc_ChannelPost
sc_ChannelPost:
    mov     w8, #SYS_CHANNEL_POST_NUMBER
    svc     #0
    ret

    .globl sc_InterruptRoute
sc_InterruptRoute:
    mov     w8, #SYS_INTERRUPT_ROUTE_NUMBER
    svc     #0
    ret

    .globl sc_DeviceTransfer
sc_DeviceTransfer:
    mov     w8, #SYS_DEVICE_TRANSFER_NUMBER
    svc     #0
    ret

    .globl sc_ChannelConnect
sc_ChannelConnect:
    mov     w8, #SYS_CHANNEL_CONNECT_NUMBER
    svc     #0
    ret

    .globl sc_ChannelCall
sc_ChannelCall:
    mov     w8, #SYS_CHANNEL_CALL_NUMBER
    svc     #0
    ret

    .globl sc_ChannelReceiveFrom
sc_ChannelReceiveFrom:
    mov     w8, #SYS_CHANNEL_RECEIVE_FROM_NUMBER
    svc     #0
    ret

    .globl sc_ChannelClientGrant
sc_ChannelClientGrant:
    mov     w8, #SYS_CHANNEL_CLIENT_GRANT_NUMBER
    svc     #0
    ret

    .globl sc_ProgramTakeOver
sc_ProgramTakeOver:
    mov     w8, #SYS_PROGRAM_TAKE_OVER_NUMBER
    svc     #0
    ret

    .globl sc_ProgramHandOver
sc_ProgramHandOver:
    mov     w8, #SYS_PROGRAM_HAND_OVER_NUMBER
    svc     #0
    ret

    .globl sc_ServerRestart
sc_ServerRestart:
    mov     w8, #SYS_SERVER_RESTART_NUMBER
    svc     #0
    ret

    .globl sc_ProgramPassState
sc_ProgramPassState:
    mov     w8, #SYS_PROGRAM_PASS_STATE_NUMBER
    svc     #0
    ret

    .globl sc_ProgramTakeState
sc_ProgramTakeState:
    mov     w8, #SYS_PROGRAM_TAKE_STATE_NUMBER
    svc     #0
    ret

    .globl sc_ChannelNotify
sc_ChannelNotify:
    mov     w8, #SYS_CHANNEL_NOTIFY_NUMBER
    svc     #0
    ret

    .globl sc_ChannelMapRings
sc_ChannelMapRings:
    mov     w8, #SYS_CHANNEL_MAP_RINGS_NUMBER
    svc     #0
    ret

    .globl sc_EventWait
sc_EventWait:
    mov     w8, #SYS_EVENT_WAIT_NUMBER
    svc     #0
    ret

    .globl sc_ProgramPassMoreState
sc_ProgramPassMoreState:
    mov     w8, #SYS_PROGRAM_PASS_MORE_STATE_NUMBER
    svc     #0
    ret

    .globl sc_ConsoleRead
sc_ConsoleRead:
    mov     w8, #SYS_CONSOLE_READ_NUMBER
    svc     #0
    ret

    .globl sc_Manage
sc_Manage:
    mov     w8, #SYS_MANAGE_NUMBER
    svc     #0
    ret

    .globl sc_Inspect
sc_Inspect:
    mov     w8, #SYS_INSPECT_NUMBER
    svc     #0
    ret
