// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "platform/address_space_layout.h"

//
//  RP1 platform/config surface: base addresses, GPIO pin muxing, pad
//      configuration, and clock resolution for RP1, the PCIe-attached
//      southbridge that owns the 40-pin header on RPi5.
//
//  RP1 is reached over the PCIe link the bootloader leaves up at OS entry
//      (see resources/config.txt's pciex4_reset=0), at WINDOW_BASE: newer
//      firmware maps RP1 elsewhere, and the hypervisor then adds this window
//      -- there is no bare-metal PCIe root-complex driver yet. This
//      dependency is real and acknowledged; a full PCIe host-bridge
//      driver remains future work.
//

namespace RP1
{
    //  WINDOW_BASE is the PHYSICAL base of RP1's PCIe outbound window -- that is what the
    //      page tables map (L1 slots 124-127, see RPI5_RP1_WINDOW_L1_START) and it must
    //      stay physical.  Every register base below is a KERNEL VA, because every one of
    //      them is DEREFERENCED: Read32/Write32 here, and PL011UARTBase for the two UART
    //      bases (rpi5_uart0.h / rpi5_uart1.h), which never pass through Read32 at all.
    //      Deriving them from WINDOW_VA converts both paths in one place (R1).

    constexpr uint64_t WINDOW_BASE = 0x1F00000000ULL;
    constexpr uint64_t WINDOW_VA   = PhysicalToKernelVirtualAddress(WINDOW_BASE);

    constexpr uint64_t CLOCKS_BASE = WINDOW_VA + 0x00018000ULL;
    constexpr uint64_t GPIO_BASE   = WINDOW_VA + 0x000D0000ULL;
    constexpr uint64_t PADS_BASE   = WINDOW_VA + 0x000F0000ULL;
    constexpr uint64_t UART0_BASE  = WINDOW_VA + 0x00030000ULL;
    constexpr uint64_t UART1_BASE  = WINDOW_VA + 0x00034000ULL;
    
    //  Bank 0 covers pins 0-27 -- the only bank implemented so far (pins
    //      0/1 for UART1 and 14/15 for UART0 fall inside it). Banks 1/2
    //      (pins 28-53) are not yet supported by SetPinFunction/ConfigurePadFor*.

    constexpr uint32_t PADS_BANK0_OFFSET = 0x0004;

    //  FUNCSEL values, from pinctrl-rp1.c's PIN() tables.
    //      UART0: pins 14 (TXD) and 15 (RXD), funcsel=4.
    //      UART1: pins 0 (TXD) and 1 (RXD), funcsel=2.

    constexpr uint32_t FUNCSEL_UART0 = 4;
    constexpr uint32_t FUNCSEL_UART1 = 2;

    //  RP1's clock generator has one CTRL/DIV_INT register pair per clock
    //      output. AUXSRC (CTRL bits[9:5]) selects the parent; rate =
    //      parent_hz / DIV_INT (no fractional divider on these clocks).
    //      Structured so a future RP1 clock (SPI, I2C, ...) reuses
    //      ResolveClockRateHz() instead of duplicating the AUXSRC switch.

    struct ClockRegs
    {
        uint32_t ctrl_offset;
        uint32_t div_int_offset;
    };

    constexpr ClockRegs CLK_UART0{0x54, 0x58};
    constexpr ClockRegs CLK_UART1{0x5C, 0x60};

    //  Pin function select (CTRL.FUNCSEL, bits[4:0]) -- bank 0 only.

    void SetPinFunction(uint32_t pin, uint32_t funcsel);

    //  Pad configuration -- generalized names (not "Tx"/"Rx") since a pad
    //      is just an output or an input pad; UART TX is an output pad,
    //      UART RX is an input pad with a pull-up.

    void ConfigurePadForOutput(uint32_t pin);
    void ConfigurePadForInput(uint32_t pin, bool pull_up);

    //  Resolves a clock's live rate in Hz by reading CTRL.AUXSRC and
    //      DIV_INT. Fails closed: returns 0 and logs which AUXSRC value
    //      could not be resolved, rather than guessing, for any AUXSRC
    //      value this table doesn't cover.

    uint32_t ResolveClockRateHz(const ClockRegs &clock);

    //  Pad configuration for a pin muxed to a peripheral function (UART, SPI, ...).
    //      Matches pinctrl-rp1.c's rp1_set_fsel(): both IN_ENABLE and OUTPUT are left
    //      enabled unconditionally -- direction is controlled by the peripheral itself
    //      via the GPIO CTRL register's OUTOVER/OEOVER fields (set to PERI by
    //      SetPinFunction), not by the pad. The TX/RX distinction in
    //      ConfigurePadForOutput/ConfigurePadForInput only applies to pure
    //      software-GPIO (RIO) mode -- do not use those for a peripheral-muxed pin.

    void ConfigurePeripheralPad(uint32_t pin, bool pull_up);
}