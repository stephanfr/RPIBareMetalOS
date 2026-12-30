// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The program's only wait, but for its calls to other programs: for any event, or until 'timeout_us' has passed.  An event may be
//      for something else than the caller waits for, so it looks again.
//
//  Hands over if the program is being swapped, and then returns only if the swap was called off.

void AwaitEvent(uint64_t timeout_us);

//  For 'duration_us', whatever events come.

void Pause(uint64_t duration_us);
