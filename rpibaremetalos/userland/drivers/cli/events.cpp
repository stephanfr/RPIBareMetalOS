// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "events.h"

#include "management.h"
#include "system_calls.h"

void AwaitEvent(uint64_t timeout_us)
{
    uint64_t events = 0;

    sc_EventWait(timeout_us, &events);

    if ((events & EVENT_HAND_OVER) != 0)
    {
        sc_DriverHandOver();
    }
}
