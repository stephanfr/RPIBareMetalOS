// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "platform/address_space.h"
#include "task/task_errors.h"

namespace task
{
    //  Maps the page of start information (uapi/start_information.h) at USER_START_BASE in a process about to start.

    TaskResultCodes MapStartInformation(AddressSpace &address_space, uint64_t argument, uint64_t heap_limit);
}
