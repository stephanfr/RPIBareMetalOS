// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <array>
#include <optional>
#include <string_view>

#include "heaps.h"
#include "inspection.h"
#include "system_calls.h"

//  A field of the kernel's, which may fill it.

template <size_t N>
minstd::string_view TextOf(const char (&field)[N])
{
    return minstd::string_view(field, strnlen(field, N));
}

//  Calls visit(const Entry &) for each of the subject's entries (inspection.h).  False if the kernel gave no more before the end.

template <typename Entry, typename Visit>
bool InspectEach(uint32_t subject, Visit visit)
{
    using entry_page = minstd::array<Entry, INSPECTION_REPLY_MAX / sizeof(Entry)>;

    auto page = dynamic_new<entry_page>();

    if (!page)
    {
        return false;
    }

    for (uint64_t first = 0;;)
    {
        const int count = sc_Inspect(subject, first, page->data(), sizeof(entry_page));

        if (count <= 0)
        {
            return count == 0;
        }

        for (int i = 0; i < count; i++)
        {
            visit((*page)[i]);
        }

        first += static_cast<uint64_t>(count);
    }
}

//  Null if the kernel didn't give it.

inline minstd::unique_ptr<SystemInformation> InspectSystem()
{
    auto system = dynamic_new<SystemInformation>();

    if (system && (sc_Inspect(INSPECT_SYSTEM, 0, system.get(), sizeof(SystemInformation)) == 1))
    {
        return system;
    }

    return minstd::unique_ptr<SystemInformation>();
}

minstd::optional<DriverInformation> InspectDriver(minstd::string_view name);
