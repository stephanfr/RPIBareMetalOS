// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What the kernel does for a device's driver, whichever file that comes from.

#include "devices/user_device_registry.h"

//  Whether this board has the device, and it works.

bool UserDevicePresent(UserDeviceId id);

//  What its driver is told of it at its start (StartInformation), such as which controller it is.

unsigned long UserDeviceArgument(UserDeviceId id);

//  Some must start from a known state: the program manager resets them before each start of the driver.  May sleep.

bool HasUserDeviceReset(UserDeviceId id);
void ResetUserDevice(UserDeviceId id);

#ifdef WITH_TESTS

//  For the next start of the test timer's driver, and only that one: the flags of hello.c's case 19, which it is.

void SetTestTimerFlags(unsigned long flags);

#endif
