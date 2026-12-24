// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The Pi 3's DWC2 USB host controller: what the kernel does for it before its EL0 driver starts.  The driver reaches
//      the controller only through DEVICE_NAME_USB; the power cycle and the DMA window stay here.

//  True on a Pi 3, hardware or QEMU.  The Pi 4 and Pi 5 have no USB device in the registry, so no driver starts there.

bool UsbPresent();

//  Before each start of the USB driver, on the driver manager's task: cleans the channel's data area, clears the DMA
//      window, power-cycles the controller through the firmware, and declares the window again.  Logs an error if any
//      step fails.

void CycleUsbPower();

//  USB_ARGUMENT(bus address) for the USB driver: the data area's bus address, which is the controller's DMA window.

unsigned long UsbDriverArgument();
