// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <inplace_vector>

#include "services/uuid.h"
#include "uapi/inspection.h"
#include "uapi/management.h"

//  What programs ask of the WiFi chip (MANAGEMENT_WIFI, uapi/management.h).  What waits for the chip, a scan, a join or a leave, runs
//      on a task of its own.

//  Once, after the task manager runs.  Starts no task on a board without a chip.

bool StartWiFiRequests();

//  A MANAGEMENT_* result.  'asker' gets EVENT_COMMAND_FINISHED at the end of what goes on after the call.  'request' is the program's,
//      unchecked.

int RequestWiFi(const ManagementWiFi &request, const UUID &asker);

bool WiFiRequestRunning();

WiFiResult LastWiFiResult();

using WiFiNetworks = minstd::inplace_vector<WiFiScanEntry, WIFI_MAX_SCAN_ENTRIES>;

WiFiNetworks LastWiFiNetworks();
