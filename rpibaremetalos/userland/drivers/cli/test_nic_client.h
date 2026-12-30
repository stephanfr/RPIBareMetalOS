// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "packet_ring.h"

//  Asks the test NIC's driver (packet_ring.h), which plays the network's other host.  CHANNEL_SUCCESS once it did what it was asked.

int AskTestNic(const TestNicRequest &request, TestNicReply &reply);
