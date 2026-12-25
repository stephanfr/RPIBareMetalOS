// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "driver_record.h"
#include "console.h"
#include "user_devices.h"

DRIVER_RECORD = {
    DRIVER_RECORD_HEADER,
    .version_ = 1,
    .name_ = "console",
    .devices_ = {DEVICE_NAME_CONSOLE_UART},
    .serves_ = {CHANNEL_NAME_CONSOLE},
};
