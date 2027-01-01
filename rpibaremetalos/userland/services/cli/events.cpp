// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "events.h"

#include "devices/physical_timer.h"
#include "management.h"
#include "system_calls.h"

void AwaitEvent(uint64_t timeout_us)
{
    uint64_t events = 0;

    sc_EventWait(timeout_us, &events);

    if ((events & EVENT_HAND_OVER) != 0)
    {
        sc_ProgramHandOver();
    }
}

void Pause(uint64_t duration_us)
{
    const auto end = PhysicalTimer::Now() + microseconds(duration_us);

    for (auto now = PhysicalTimer::Now(); now < end; now = PhysicalTimer::Now())
    {
        AwaitEvent(static_cast<uint64_t>(minstd::chrono::duration_cast<microseconds>(end - now).count()) + 1);
    }
}
