// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Trap-and-emulate for VM 1's mediated pages: the load or store that faulted is
//      done here, by the page's device filter, and VM 1 resumes after it.

#include "hypervisor_internal.h"

#include "hypervisor_memory.h"
#include "hypervisor_mmu.h"
#include "hypervisor_mmio.h"
#include "hypervisor_uart.h"
#include "hypervisor_update.h"

#define INSTRUCTION_SIZE 4 //  AArch64: ISV = 1 is only ever set for a 32-bit instruction

//  IPA == PA: the access goes to the hardware as VM 1 made it, at its size.  Callers pass only aligned accesses.

static uint32_t PassThrough(uint64_t address, const HypervisorMmioAccess *access, uint64_t *value)
{
    const uint32_t faulted = access->write ? HypDeviceStore(address, access->size, *value)
                                           : HypDeviceLoad(address, access->size, value);

    return faulted ? HYP_ACCESS_DEVICE_FAULT : HYP_ACCESS_DONE;
}

//  A load from the one address EL2's tables leave unmapped: a translation fault, and nothing on the bus.

static uint32_t FaultOnPurpose(void)
{
    uint64_t value;

    return HypDeviceLoad(HYPERVISOR_EL2_FAULT_ADDRESS, 4, &value) ? HYP_ACCESS_DEVICE_FAULT : HYP_ACCESS_REFUSED;
}

static void ReportRefusedDma(volatile HypervisorState *state, uint64_t ipa)
{
    if (state->uart_initialized)
    {
        HypUartPuts(state->board, "\nHYP SDHCI: DMA refused, write to ");
        HypUartPutHex(state->board, ipa);
        HypUartPuts(state->board, " passed without its DMA bits\n");
    }
}

static uint32_t FilterSdhci(volatile HypervisorState *state, uint64_t offset, uint64_t ipa,
                            const HypervisorMmioAccess *access, uint64_t *value)
{
    switch (HypervisorSdhciFilter(state->board, offset, access, value))
    {
    case HYP_SDHCI_PASS_DMA_CLEARED:
        ReportRefusedDma(state, ipa);
        return PassThrough(ipa, access, value);

    case HYP_SDHCI_PASS:
        return PassThrough(ipa, access, value);

    case HYP_SDHCI_IGNORE:
        return HYP_ACCESS_DONE;

    default:
        return HYP_ACCESS_REFUSED;
    }
}

static void ReportRefusedUsb(volatile HypervisorState *state, uint64_t ipa)
{
    if (state->uart_initialized)
    {
        HypUartPuts(state->board, "\nHYP USB: refused write to ");
        HypUartPutHex(state->board, ipa);
        HypUartPuts(state->board, "\n");
    }
}

#define DWC2_CHANNEL_FIRST 0x500
#define DWC2_CHANNEL_LAST 0x600
#define DWC2_CHANNEL_STRIDE 0x20
#define DWC2_HCCHAR 0x00
#define DWC2_HCTSIZ 0x10
#define DWC2_HCDMA 0x14

static uint32_t FilterUsb(volatile HypervisorState *state, uint64_t offset, uint64_t ipa,
                          const HypervisorMmioAccess *access, uint64_t *value)
{
    HypervisorUsbChannelLive live = {0, 0, 0};

    if (access->write && (offset >= DWC2_CHANNEL_FIRST) && (offset < DWC2_CHANNEL_LAST))
    {
        const uint64_t channel_base = ipa - offset + DWC2_CHANNEL_FIRST +
                                      ((offset - DWC2_CHANNEL_FIRST) / DWC2_CHANNEL_STRIDE) * DWC2_CHANNEL_STRIDE;
        uint64_t hcchar = 0;
        uint64_t hctsiz = 0;
        uint64_t hcdma = 0;

        if (HypDeviceLoad(channel_base + DWC2_HCCHAR, 4, &hcchar) || HypDeviceLoad(channel_base + DWC2_HCTSIZ, 4, &hctsiz) ||
            HypDeviceLoad(channel_base + DWC2_HCDMA, 4, &hcdma))
        {
            return HYP_ACCESS_DEVICE_FAULT;
        }

        live.hcchar = (uint32_t)hcchar;
        live.hctsiz = (uint32_t)hctsiz;
        live.hcdma = (uint32_t)hcdma;
    }

    switch (HypervisorUsbFilter(state->usb_window_base, state->usb_window_size, offset, access, value, &live))
    {
    case HYP_USB_PASS:
        return PassThrough(ipa, access, value);

    case HYP_USB_IGNORE:
        return HYP_ACCESS_DONE;

    default:
        if (access->write)
        {
            ReportRefusedUsb(state, ipa);
        }

        return HYP_ACCESS_REFUSED;
    }
}

static uint32_t Filter(volatile HypervisorState *state, const HypervisorMediatedDevice *device, uint64_t ipa,
                       const HypervisorMmioAccess *access, uint64_t *value)
{
    switch (device->kind)
    {
    case HYPERVISOR_DEVICE_MMIO_TEST:
        if (ipa - device->base == HYPERVISOR_MMIO_TEST_DEVICE_FAULT)
        {
            return FaultOnPurpose();
        }

        return HypervisorMmioTestDevice(state->mmio_test_registers, ipa - device->base, access, value)
                   ? HYP_ACCESS_DONE
                   : HYP_ACCESS_REFUSED;

    case HYPERVISOR_DEVICE_MAILBOX_PAGE:
        if (!HypervisorMailboxPagePassesThrough(state->board, ipa - device->base, access))
        {
            return HYP_ACCESS_REFUSED;
        }

        return PassThrough(ipa, access, value);

    case HYPERVISOR_DEVICE_SDHCI:
        return FilterSdhci(state, ipa - device->base, ipa, access, value);

    case HYPERVISOR_DEVICE_USB:
        return FilterUsb(state, ipa - device->base, ipa, access, value);

    default:
        return HYP_ACCESS_REFUSED;
    }
}

static uint32_t Complete(HypervisorFrame *frame, const HypervisorMmioAccess *access, uint64_t value, uint32_t result)
{
    if (result != HYP_ACCESS_DONE)
    {
        return result;
    }

    if (!access->write && (access->reg != HYP_MMIO_REGISTER_ZERO))
    {
        frame->x[access->reg] = HypervisorMmioLoadResult(access, value);
    }

    WRITE_SYSREG(ELR_EL2, READ_SYSREG(ELR_EL2) + INSTRUCTION_SIZE);

    return HYP_ACCESS_DONE;
}

uint32_t HypervisorMediate(volatile HypervisorState *state, HypervisorFrame *frame, uint64_t esr, uint64_t ipa)
{
    HypervisorMmioAccess access;
    HypervisorMediatedDevice device;

    if (!HypervisorMmioDecode(esr, &access) ||
        !HypervisorMediatedDeviceFor(state->board, state->stage2.pool_base, ipa, &device))
    {
        return HYP_ACCESS_REFUSED;
    }

    uint64_t value = access.write ? HypervisorMmioStoreValue(&access, frame->x) : 0;

    const uint32_t result = Filter(state, &device, ipa, &access, &value);

    return Complete(frame, &access, value, result);
}

uint32_t HypervisorPassThrough(HypervisorFrame *frame, uint64_t esr, uint64_t ipa)
{
    HypervisorMmioAccess access;

    if (!HypervisorMmioDecode(esr, &access) || ((ipa % access.size) != 0))
    {
        return HYP_ACCESS_REFUSED;
    }

    uint64_t value = access.write ? HypervisorMmioStoreValue(&access, frame->x) : 0;

    const uint32_t result = PassThrough(ipa, &access, &value);

    return Complete(frame, &access, value, result);
}

//  The test device is emulated here, a word at a time.

static void TransferTestDevice(volatile HypervisorState *state, uint64_t offset, uint64_t buffer, uint64_t words,
                               uint32_t to_device)
{
    const HypervisorMmioAccess access = {4, to_device, 0, 0, 0};

    for (uint64_t word = buffer; word < buffer + words * 4; word += 4)
    {
        uint64_t value = to_device ? HypRead32(word) : 0;

        (void)HypervisorMmioTestDevice(state->mmio_test_registers, offset, &access, &value);

        if (!to_device)
        {
            HypWrite32(word, (uint32_t)value);
        }
    }
}

uint64_t HypervisorDeviceTransfer(HypervisorFrame *frame)
{
    volatile HypervisorState *state = HYP_STATE;
    const uint64_t port = frame->x[1];
    const uint64_t buffer = frame->x[2];
    const uint64_t words = frame->x[3];
    const uint64_t direction = frame->x[4];

    HypervisorMediatedDevice device;

    int64_t result = state->stage2_built ? HypervisorTransferCheck(&state->stage2, state->board, state->stage2.pool_base, port,
                                                                   buffer, words, direction, &device)
                                         : HVC_NOT_SUPPORTED;

    if (result == HVC_SUCCESS)
    {
        const uint32_t to_device = (direction == HVC_TRANSFER_TO_DEVICE);

        if (device.kind == HYPERVISOR_DEVICE_MMIO_TEST)
        {
            TransferTestDevice(state, port - device.base, buffer, words, to_device);
        }
        else if (to_device ? HypDeviceWriteBlock(port, buffer, words) : HypDeviceReadBlock(port, buffer, words))
        {
            result = HVC_DEVICE_FAULT;
        }
    }

    DSB_SY();

    frame->x[0] = (uint64_t)result;

    return HYP_EXIT_ERET;
}

uint64_t HypervisorUsbWindow(HypervisorFrame *frame)
{
    volatile HypervisorState *state = HYP_STATE;
    const uint64_t base = frame->x[1];
    const uint64_t size = frame->x[2];

    int64_t result = state->stage2_built ? HypervisorUsbWindowCheck(&state->stage2, state->board, base, size)
                                         : HVC_NOT_SUPPORTED;

    if (result == HVC_SUCCESS)
    {
        state->usb_window_base = (size == 0) ? 0 : base;
        state->usb_window_size = size;
    }

    DSB_SY();

    frame->x[0] = (uint64_t)result;

    return HYP_EXIT_ERET;
}
