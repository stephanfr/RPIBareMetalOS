// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "program_record.h"
#include "network.h"
#include "../network/network_state_layout.h"
#include "packet_ring.h"
#include "wifi.h"

PROGRAM_RECORD = {
    PROGRAM_RECORD_HEADER,
    .kind_ = PROGRAM_KIND_SERVICE,
    .version_ = 7,
    .name_ = "network",
    .serves_ = {CHANNEL_NAME_NETWORK},
#ifdef WITH_TESTS
    .calls_ = {CHANNEL_NAME_TEST_NIC, CHANNEL_NAME_WIFI},
#else
    .calls_ = {CHANNEL_NAME_WIFI},
#endif
    .max_heap_ = 0x500000,          /* 4 MB of it for TCP's buffers on a Pi 4 or 5 */
    .state_layout_ = NETWORK_STATE_LAYOUT,
};
