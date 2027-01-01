// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "hw_rng.h"
#include "program_record.h"
#include "user_devices.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_DRIVER,
    .version_ = 3,
    .name_ = "hw-rng",
    .devices_ = {DEVICE_NAME_BCM2835_RNG, DEVICE_NAME_IPROC_RNG200},
    .serves_ = {CHANNEL_NAME_HW_RNG},
};
