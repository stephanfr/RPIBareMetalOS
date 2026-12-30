// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "program_record.h"
#include "user_devices.h"
#include "wifi.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .version_ = 5,
    .name_ = "wifi",
    .devices_ = {DEVICE_NAME_WIFI_SDIO},
    .serves_ = {CHANNEL_NAME_WIFI},
};
