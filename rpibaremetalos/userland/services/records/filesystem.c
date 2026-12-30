// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem.h"
#include "program_record.h"
#include "sd_card.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_SERVICE,
    .version_ = 6,
    .name_ = "filesystem",
    .serves_ = {CHANNEL_NAME_FILESYSTEM},
    .calls_ = {CHANNEL_NAME_SD_CARD},
    .max_heap_ = 0x400000,
    .state_layout_ = 1,             /* ServiceState::LAYOUT */
};
