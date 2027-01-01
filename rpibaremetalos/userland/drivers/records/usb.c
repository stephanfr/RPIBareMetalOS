// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "program_record.h"
#include "usb.h"
#include "user_devices.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_DRIVER,
    .version_ = 6,
    .name_ = "usb",
    .devices_ = {DEVICE_NAME_USB},
    .serves_ = {CHANNEL_NAME_USB},
};
