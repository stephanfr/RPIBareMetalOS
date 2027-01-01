// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Devices, as a driver process sees them.  Part of the user ABI (include/uapi): plain C, also included by the kernel.
//
//  sc_DeviceOpen(name, &handle, &registers) gives the calling process a device its capabilities name, for as long
//      as the process lives, and maps its registers at 'registers': Device-nGnRE, read-write, never executable.  A
//      device has one owner at a time; opening it again from the owner returns the same handle and mapping.
//
//  A device that is a bus master may have memory of its own for DMA, mapped with its registers, non-cacheable, at
//      registers + DEVICE_DMA_OFFSET.  Its size is in the header of the driver's protocol (usb.h).  It outlives the driver.
//
//  sc_InterruptWait(handle, timeout) blocks until the device's interrupt fires.  The kernel masks the line when it
//      does, so the driver clears the interrupt at the device, then calls sc_InterruptAck(handle) to unmask it.  A
//      wait may return DEVICE_SUCCESS with nothing pending: the driver checks the device.
//
//      sc_DeviceOpen("test-timer", &timer, &registers);
//      for (;;) { sc_InterruptWait(timer, 0); ...clear the device's interrupt...; sc_InterruptAck(timer); }
//
//  sc_InterruptRoute(handle, channel) has the device's interrupt also end the receive on a channel the driver serves,
//      with CHANNEL_EVENT (channels.h), so one wait covers both.  The ack is unchanged.  It lasts until the driver exits.
//
//  sc_DeviceTransfer(handle, offset, buffer, words, direction) makes 'words' 32-bit accesses to the register at
//      'offset', moving them to or from 'buffer', in one call where EL2 traps the page: an SDHCI's data port, read
//      one block at a time once the controller says the block is ready.  DEVICE_NOT_SUPPORTED means the register
//      isn't one EL2 moves blocks through, or the hypervisor predates the call: the driver makes single accesses.

#include <stdint.h>

#define DEVICE_SUCCESS              0
#define DEVICE_NOT_FOUND            -1      /* no device of that name on this board */
#define DEVICE_NOT_PERMITTED        -2      /* not in the caller's capabilities */
#define DEVICE_BUSY                 -3      /* another process owns it */
#define DEVICE_BAD_ADDRESS          -4
#define DEVICE_INVALID_HANDLE       -5      /* not a device the caller owns, or a channel it serves */
#define DEVICE_NO_INTERRUPT         -6
#define DEVICE_TIMED_OUT            -7
#define DEVICE_NO_MEMORY            -8      /* the registers could not be mapped */
#define DEVICE_NOT_SUPPORTED        -9
#define DEVICE_FAULTED              -10     /* the device faulted part way: the transfer's data is incomplete */

#define DEVICE_NAME_LENGTH          32      /* including the terminating NUL */
#define DEVICE_WAIT_FOREVER         0       /* sc_InterruptWait's timeout */
#define DEVICE_DMA_OFFSET           0x80000

#define DEVICE_TRANSFER_MAX_WORDS   128     /* one 512-byte block */
#define DEVICE_TRANSFER_TO_BUFFER   0
#define DEVICE_TRANSFER_TO_DEVICE   1

//  The registers of system timer compare channel 3, which the kernel leaves free, and its interrupt: for testing the
//      device calls.  CS at 0x00, CLO at 0x04, C3 at 0x18.

#define DEVICE_NAME_TEST_TIMER      "test-timer"

//  The hardware RNG, by its register layout: the Pi 3's, and the Pi 4's and 5's.  A board has one of them.

#define DEVICE_NAME_BCM2835_RNG     "bcm2835-rng"
#define DEVICE_NAME_IPROC_RNG200    "iproc-rng200"

//  The console's PL011 UART: the SoC's UART0 on the Pi 3 and 4, RP1's on the Pi 5.  Its interrupt is the receive and
//      transmit interrupts.  The kernel sets up its pins, clock and baud rate at boot.

#define DEVICE_NAME_CONSOLE_UART    "console-uart"

//  The SD card's controller: the Pi 3's SDHOST (not an SDHCI), the Pi 4's EMMC2 (the legacy controller under QEMU,
//      where the card is), the Pi 5's BCM2712.  EL2 traps the SDHCI pages and refuses their DMA, so they are driven
//      by PIO; the Pi 3's SDHOST page is allowed, it not being a bus master.  The kernel sets the pins at boot.

#define DEVICE_NAME_SD_CARD         "sd-card"

//  The WiFi chip's SDIO controller: the Pi 3's Arasan, the Pi 4's legacy Arasan, the Pi 5's sdio2.  EL2 mediates it
//      as it does the SD card's.  The kernel sets its pins and powers the chip at boot.  QEMU has no chip, and on its
//      raspi4b this controller holds the SD card, so there it isn't found.

#define DEVICE_NAME_WIFI_SDIO       "wifi-sdio"

//  The Pi 3's DWC2 USB host controller, first page.  EL2 mediates it and checks every DMA address against the
//      device's DMA memory.  The Pi 4 and Pi 5 have no entry: their USB hosts are out of scope.

#define DEVICE_NAME_USB             "usb"

//  The screen's memory, which the firmware set aside at boot for the resolution that the monitor asked for.  It has no registers:
//      sc_DeviceOpen gives the address of the first pixel, in memory mapped Normal non-cacheable, so any store will do.  Its shape is
//      in the driver's argument (video.h).  Without a monitor there may be none.

#define DEVICE_NAME_FRAMEBUFFER     "framebuffer"

//  Device registers take single 32-bit loads and stores, or a byte store where a register needs one.  A load or store pair, or one that writes back its base
//      register, can't be emulated where EL2 traps the page, so these pin the instruction rather than leave it to the
//      compiler.

static inline uint32_t DeviceRead32(uint64_t address)
{
    uint32_t value;

    __asm__ volatile("ldr %w0, [%1]" : "=r"(value) : "r"(address) : "memory");

    return value;
}

static inline void DeviceWrite32(uint64_t address, uint32_t value)
{
    __asm__ volatile("str %w0, [%1]" : : "r"(value), "r"(address) : "memory");
}

static inline void DeviceWrite8(uint64_t address, uint8_t value)
{
    __asm__ volatile("strb %w0, [%1]" : : "r"(value), "r"(address) : "memory");
}
