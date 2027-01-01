// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

namespace task
{
    class TaskImpl;
}

//  sc_Inspect for 'task', the caller, whose address 'reply' is (uapi/inspection.h).

int Inspect(const task::TaskImpl &task, uint32_t subject, uint64_t first, uint64_t reply, uint64_t length);
