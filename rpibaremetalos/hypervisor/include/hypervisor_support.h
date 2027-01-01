// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Pure helpers with no register or MMIO access, so the host unit tests can compile them.

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define HYP_HEX_BUFFER_SIZE 19     //  "0x" + 16 digits + NUL
#define HYP_DECIMAL_BUFFER_SIZE 21 //  20 digits + NUL

    //  "0x" and the digits without leading zeros, upper case ("0x0" for zero).  Returns the length without the NUL.

    uint32_t HypFormatHex(char *buffer, uint64_t value);

    uint32_t HypFormatDecimal(char *buffer, uint64_t value);

    //  The same divisor arithmetic as the kernel's PL011 driver, so its re-initialization programs identical values.

    void HypPL011Divisors(uint32_t clock_hz, uint32_t baud, uint32_t *ibrd, uint32_t *fbrd);

    //  RP1 clock generator output rate from its CTRL and DIV_INT registers.  0 when the clock is off or its parent is
    //      not one this decodes; the UART then stays uninitialized.

    uint32_t HypRP1ClockRateHz(uint32_t ctrl, uint32_t div_int);

#define HYP_RP1_CLOCK_XOSC_CTRL 0x840u //  a CTRL value: enabled, from the 50 MHz crystal

    //  One outbound window of the Pi 5's PCIe root complex, as its registers hold it: the CPU addresses it answers and
    //      the PCI address they reach.

#define HYP_PCIE_WINDOWS 4

    typedef struct HypPcieWindow
    {
        uint32_t pci_low;
        uint32_t pci_high;
        uint32_t base_limit;
        uint32_t base_high;
        uint32_t limit_high;
    } HypPcieWindow;

    //  The firmware reaches RP1 at 0x1F00000000 or, since some release after 2024-09-23, at 0x1C00000000.  This OS uses
    //      the first.  The index of the window to write 'window' to so RP1 answers there too, or HYP_PCIE_WINDOWS when
    //      it already does or can't be made to.

    uint32_t HypRP1WindowToAdd(const HypPcieWindow windows[HYP_PCIE_WINDOWS], HypPcieWindow *window);

    //  A VideoCore mailbox property message, HYP_MAILBOX_CLOCK_RATE_WORDS long, with one GET_CLOCK_RATE tag, and its
    //      answer: the rate in Hz, or 0 unless the firmware answered successfully for that clock.

#define HYP_MAILBOX_CLOCK_RATE_WORDS 8
#define HYP_MAILBOX_CLOCK_UART 2

    void HypMailboxClockRateRequest(uint32_t *message, uint32_t clock_id);
    uint32_t HypMailboxClockRate(const uint32_t *message, uint32_t clock_id);

    //  The same, with one GET_VC_MEMORY tag.  The answer is 1 with the firmware's base and size, as it reported them,
    //      or 0 unless it answered successfully.

#define HYP_MAILBOX_VC_MEMORY_WORDS 8

    void HypMailboxVideoCoreMemoryRequest(uint32_t *message);
    uint32_t HypMailboxVideoCoreMemory(const uint32_t *message, uint32_t *base, uint32_t *size);

    //  Works on every board without knowing which: the A76 (Pi 5) sets MPIDR.MT and puts the core in Aff1.

    uint32_t HypCoreIndex(uint64_t mpidr);

    //  MDCR_EL2: the debug, OS lock and debug ROM registers trap, as nothing in VM 1 uses them, and every one of the core's
    //      event counters, PMCR_EL0.N, is left to EL1: HPMN = 0 isn't a safe value.  Debug exceptions, a brk's among them,
    //      stay EL1's (TDE clear).

    uint64_t HypMonitorDebugConfig(uint64_t pmcr_el0);

    //  A wait on a device, with the counter it is timed by.

    typedef struct HypTimedWait
    {
        uint32_t (*busy)(void *context);
        uint64_t (*ticks)(void *context);
        void *context;
    } HypTimedWait;

    //  1 once the device isn't busy; 0 when it still is after 'limit' ticks.  Always looks at least once.

    uint32_t HypWaitWhileBusy(const HypTimedWait *wait, uint64_t limit);

    //  The same for each byte of a stream: after one timeout sets '*stalled', and doesn't wait again until it has found
    //      the device ready, so a stuck device costs one limit and not one a byte.

    uint32_t HypWaitToSend(const HypTimedWait *wait, uint64_t limit, volatile uint32_t *stalled);

    //  Never null.

    const char *HypBoardName(uint32_t board);

#ifdef __cplusplus
}
#endif
