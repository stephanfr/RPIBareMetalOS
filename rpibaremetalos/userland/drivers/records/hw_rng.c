// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "driver_record.h"
#include "hw_rng.h"
#include "user_devices.h"

DRIVER_RECORD = {
    DRIVER_RECORD_HEADER,
    .version_ = 1,
    .name_ = "hw-rng",
    .devices_ = {DEVICE_NAME_BCM2835_RNG, DEVICE_NAME_IPROC_RNG200},
    .serves_ = {CHANNEL_NAME_HW_RNG},
};
