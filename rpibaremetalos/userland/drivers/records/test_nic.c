// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "packet_ring.h"
#include "program_record.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_DRIVER,
    .version_ = 10,
    .name_ = "test-nic",
    .serves_ = {CHANNEL_NAME_TEST_NIC},
};
