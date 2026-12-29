// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "driver_record.h"
#include "management.h"

DRIVER_RECORD = {
    DRIVER_RECORD_HEADER,
    .version_ = 1,
    .name_ = "cli",
    .max_heap_ = 0x100000,
    .system_ = SYSTEM_CONTROL | SYSTEM_CONSOLE_INPUT,
};
