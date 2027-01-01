// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem.h"
#include "management.h"
#include "network.h"
#include "packet_ring.h"
#include "program_record.h"
#include "usb.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_SERVICE,
    .version_ = 8,
    .name_ = "cli",
#ifdef WITH_TESTS
    .calls_ = {CHANNEL_NAME_FILESYSTEM, CHANNEL_NAME_NETWORK, CHANNEL_NAME_USB, CHANNEL_NAME_TEST_NIC},
#else
    .calls_ = {CHANNEL_NAME_FILESYSTEM, CHANNEL_NAME_NETWORK, CHANNEL_NAME_USB},
#endif
    .max_heap_ = 0x400000,
    .system_ = SYSTEM_CONTROL | SYSTEM_CONSOLE_INPUT | SYSTEM_INSPECT,
};
