// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The WiFi chip (CYW43455) on the Pi 4 and Pi 5: what the kernel does for it before its EL0 driver starts.  The
//      driver reaches the chip only through the SDIO controller (DEVICE_NAME_WIFI_SDIO); pins and power stay here.

//  A Pi 4 or Pi 5 on hardware.  QEMU has no chip.

bool WiFiPresent();

//  At boot, before stage-2 is on: routes the SDIO controller to the chip's pins and turns the chip on.  The Pi 5's
//      WL_ON is BCM2712 GPIO 28; the Pi 4's is on the firmware's GPIO expander, which the firmware leaves on.

void PrepareWiFi();

//  How PrepareWiFi() set the pins, for diagnosis: the Pi 5's mux depends on the SoC stepping.

const char *WiFiPinout();

//  SD_CARD_ARGUMENT(controller, base clock) for the WiFi driver.

unsigned long WiFiDriverArgument();

//  Before each start of the WiFi driver, on the program manager's task: the Pi 5 turns the chip off and on through
//      WL_ON, so every driver meets a chip fresh from power-on.  The Pi 4's WL_ON is on the firmware's expander, out
//      of the kernel's reach once stage-2 is on; there the driver's SDIO I/O reset has to do.

void CycleWiFiPower();

//  The Pi 5's WiFi MAC, which its firmware writes only into the device tree.  False elsewhere, or for an all-zero one.

bool WiFiMacAddress(uint8_t mac[6]);
