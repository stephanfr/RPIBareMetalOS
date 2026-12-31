// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "hypervisor_internal.h"

#include "hypervisor_hvc.h"
#include "hypervisor_support.h"
#include "hypervisor_uart.h"
#include "hypervisor_update.h"

#include "psci.h"

#define ESR_SMC_IMMEDIATE_MASK 0xFFFFull

extern const uint8_t __hyp_device_access_start[];
extern const uint8_t __hyp_device_access_end[];
extern const uint8_t HypDeviceAccessFaulted[];

static void UartPutc(void *context, char c)
{
    HypUartPutc(*(const uint32_t *)context, c);
}

void HypervisorHandleSyncCurrent(HypervisorFrame *frame)
{
    if (!HypervisorDeviceFaultRecoverable(READ_SYSREG(ESR_EL2), READ_SYSREG(ELR_EL2), (uint64_t)__hyp_device_access_start,
                                          (uint64_t)__hyp_device_access_end))
    {
        HypervisorFatal(frame, HYP_VECTOR_CURRENT_SPX_SYNC);
    }

    WRITE_SYSREG(ELR_EL2, (uint64_t)HypDeviceAccessFaulted);
}

static void PutField(uint32_t board, const char *name, uint64_t value)
{
    HypUartPuts(board, name);
    HypUartPutHex(board, value);
}

//  An instruction EL2 traps but doesn't carry out, such as an access to a debug register, is undefined to VM 1: that
//      kills an EL0 task, and stops a kernel that uses one.

static uint64_t RefuseInstruction(HypervisorFrame *frame, uint64_t esr)
{
    volatile HypervisorState *state = HYP_STATE;
    const uint64_t elr = READ_SYSREG(ELR_EL2);
    const uint64_t spsr = READ_SYSREG(SPSR_EL2);

    HypervisorInjectedException injected;

    if (HypervisorInjectUndefined(spsr, READ_SYSREG(VBAR_EL1), READ_SYSREG(SCTLR_EL1), &injected) != 0)
    {
        HypervisorFatal(frame, HYP_VECTOR_LOWER_AARCH64_SYNC);
    }

    HypervisorDeliver(&injected);

    if (state->uart_initialized)
    {
        HypUartPuts(state->board, "\nHYP TRAP core=");
        HypUartPutDecimal(state->board, HypCoreIndex(READ_SYSREG(MPIDR_EL1)));
        HypUartPuts(state->board, (spsr & 0xF) ? " el=1" : " el=0");
        PutField(state->board, " esr=", esr);
        PutField(state->board, " pc=", elr);
        HypUartPuts(state->board, " refused\n");
    }

    return HYP_EXIT_ERET;
}

//  SMCCC: x0-x3 in, the result in x0, and x4-x17 may change.

static uint64_t CallEl3(uint64_t function, uint64_t argument0, uint64_t argument1, uint64_t argument2)
{
    register uint64_t x0 __asm__("x0") = function;
    register uint64_t x1 __asm__("x1") = argument0;
    register uint64_t x2 __asm__("x2") = argument1;
    register uint64_t x3 __asm__("x3") = argument2;

    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");

    return x0;
}

//  Unlike after an hvc, ELR_EL2 points at a trapped smc, not past it.

static uint64_t HandleSmc(HypervisorFrame *frame, uint64_t esr)
{
    const uint32_t function = (uint32_t)frame->x[0];

    WRITE_SYSREG(ELR_EL2, READ_SYSREG(ELR_EL2) + 4);

    if (((esr & ESR_SMC_IMMEDIATE_MASK) == 0) && HypervisorSmcAllowed(function))
    {
        frame->x[0] = CallEl3(function, frame->x[1], frame->x[2], frame->x[3]);
    }
    else
    {
        frame->x[0] = (uint64_t)(int64_t)PSCI_RET_NOT_SUPPORTED;
    }

    return HYP_EXIT_ERET;
}

//  Synchronous exception from AArch64 EL0 or EL1: an hvc, after which ELR_EL2 already points past it, a trapped smc, a
//      stage-2 abort, or another trapped instruction.

uint64_t HypervisorHandleSync(HypervisorFrame *frame)
{
    const uint64_t esr = READ_SYSREG(ESR_EL2);
    const uint64_t ec = (esr >> ESR_EC_SHIFT) & ESR_EC_MASK;

    if ((ec == ESR_EC_DABT_LOWER) || (ec == ESR_EC_IABT_LOWER))
    {
        return HypervisorStage2Fault(frame, esr);
    }

    if (ec == ESR_EC_SMC64)
    {
        return HandleSmc(frame, esr);
    }

    if (ec != ESR_EC_HVC64)
    {
        return RefuseInstruction(frame, esr);
    }

    volatile HypervisorState *state = HYP_STATE;
    const uint32_t core = HypCoreIndex(READ_SYSREG(MPIDR_EL1));

    switch ((uint32_t)frame->x[0])
    {
    case HVC_FN_UPDATE_PREPARE:
        return HypervisorUpdatePrepare(frame, core);

    case HVC_FN_UPDATE_JOIN:
        return HypervisorUpdateJoin(frame, state->board, core);

    case HVC_FN_UPDATE_COMMIT:
        return HypervisorUpdateCommit(frame, state->board, core);

    case HVC_FN_MEMORY_DONATE:
        return HypervisorMemoryDonate(frame, core);

    case HVC_FN_STAGE2_ENABLE:
        return HypervisorStage2Enable(frame, core);

    case HVC_FN_MAILBOX_CALL:
        return HypervisorMailboxCall(frame, core);

    case HVC_FN_STAGE2_AUDIT:
        return HypervisorStage2Audit(frame, core);

    case HVC_FN_LOCKDOWN:
        return HypervisorLockdown(frame, core);

    case HVC_FN_DEVICE_TRANSFER:
        return HypervisorDeviceTransfer(frame);

    case HVC_FN_USB_WINDOW:
        return HypervisorUsbWindow(frame);

    case HVC_FN_WIFI_POWER:
        return HypervisorWiFiPower(frame);

    default:
        break;
    }

    //  Console writes are dropped, and still succeed, when core 0 couldn't initialize the UART.

    uint32_t console_board = state->uart_initialized ? state->board : 0;

    HypervisorHvcDispatch(frame, UartPutc, &console_board);

    return HYP_EXIT_ERET;
}
