// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <optional>
#include <string_view>

#include "inspection.h"

//  Drivers and services by their names in `list drivers`.  What is asked for happens after the call, and InspectDriver() tells when.

minstd::optional<DriverInformation> InspectDriver(minstd::string_view name);

//  False if the driver isn't running.  With 'drop_state' its clients lose what it keeps for them.

bool RequestSwap(minstd::string_view name, bool drop_state = false);

//  False if there is no such driver.

bool StartDriver(minstd::string_view name);
bool StopDriver(minstd::string_view name);

//  Kills it, after which it starts again.

bool RestartDriver(minstd::string_view name);
