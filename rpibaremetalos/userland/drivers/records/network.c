// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "driver_record.h"
#include "network.h"
#include "packet_ring.h"

DRIVER_RECORD = {
    DRIVER_RECORD_HEADER,
    .version_ = 1,
    .name_ = "network",
    .serves_ = {CHANNEL_NAME_NETWORK},
    .calls_ = {CHANNEL_NAME_TEST_NIC},
    .max_heap_ = 0x500000,          /* 4 MB of it for TCP's buffers on a Pi 4 or 5 */
};
