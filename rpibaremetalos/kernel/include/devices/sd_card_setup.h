// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the SD card's driver, at EL0, needs of the kernel.  Only the filesystem service calls it.

//  Routes the Pi 3's and 4's SD pins to the controller.  Once, at boot, before the driver starts.

void PrepareSDCardPins();

//  The driver's argument: its controller family and that controller's base clock, which only the kernel can ask the
//      firmware for.  For the program manager, at each start.

unsigned long SDCardDriverArgument();
