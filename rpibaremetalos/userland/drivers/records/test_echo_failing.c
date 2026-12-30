// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "program_record.h"
#include "channels.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_DRIVER,
    .version_ = 1000,
    .name_ = "test-echo",
    .serves_ = {CHANNEL_NAME_TEST_ECHO},
    .state_layout_ = 2,             /* not test_echo.c's */
};
