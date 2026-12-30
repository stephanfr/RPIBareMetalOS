// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "driver_control.h"

#include <string.h>

#include "inspect.h"
#include "management.h"
#include "system_calls.h"

namespace
{
    using minstd::string_view;

    template <size_t N>
    bool SetName(char (&field)[N], string_view name)
    {
        if (name.length() >= N)
        {
            return false;
        }

        memcpy(field, name.data(), name.length());

        return true;
    }

    bool Manage(string_view name, uint32_t action)
    {
        ManagementDriver request = {.driver_ = {}, .action_ = action, .reserved_ = 0};

        return SetName(request.driver_, name) && (sc_Manage(MANAGEMENT_DRIVER, &request, sizeof(request)) == MANAGEMENT_SUCCESS);
    }
} // namespace

minstd::optional<DriverInformation> InspectDriver(string_view name)
{
    minstd::optional<DriverInformation> found;

    InspectEach<DriverInformation>(INSPECT_DRIVERS, [&found, name](const DriverInformation &driver)
    {
        if (TextOf(driver.name_) == name)
        {
            found = driver;
        }
    });

    return found;
}

bool RequestSwap(string_view name, bool drop_state)
{
    ManagementSwap request = {.driver_ = {}, .drop_state_ = drop_state ? 1u : 0u, .reserved_ = 0};

    return SetName(request.driver_, name) && (sc_Manage(MANAGEMENT_SWAP_DRIVER, &request, sizeof(request)) == MANAGEMENT_SUCCESS);
}

bool StartDriver(string_view name)
{
    return Manage(name, DRIVER_ACTION_START);
}

bool StopDriver(string_view name)
{
    return Manage(name, DRIVER_ACTION_STOP);
}

bool RestartDriver(string_view name)
{
    return Manage(name, DRIVER_ACTION_RESTART);
}
