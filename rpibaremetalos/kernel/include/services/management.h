// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

namespace task
{
    class TaskImpl;
}

//  sc_Manage for 'task', the caller, whose address 'request' is (uapi/management.h).

int Manage(const task::TaskImpl &task, uint32_t operation, uint64_t request, uint64_t length);
