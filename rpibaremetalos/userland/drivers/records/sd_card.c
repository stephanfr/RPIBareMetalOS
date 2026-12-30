// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "program_record.h"
#include "sd_card.h"
#include "user_devices.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_DRIVER,
    .version_ = 7,
    .name_ = "sd-card",
    .devices_ = {DEVICE_NAME_SD_CARD},
    .serves_ = {CHANNEL_NAME_SD_CARD},
};
