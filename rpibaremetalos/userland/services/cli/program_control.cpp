// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "program_control.h"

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

#ifdef WITH_TESTS
    bool Manage(string_view name, uint32_t action)
    {
        ManagementProgram request = {.program_ = {}, .action_ = action, .reserved_ = 0};

        return SetName(request.program_, name) && (sc_Manage(MANAGEMENT_PROGRAM, &request, sizeof(request)) == MANAGEMENT_SUCCESS);
    }
#endif
} // namespace

minstd::optional<ProgramInformation> InspectProgram(string_view name)
{
    minstd::optional<ProgramInformation> found;

    InspectEach<ProgramInformation>(INSPECT_PROGRAMS, [&found, name](const ProgramInformation &driver)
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
    ManagementSwap request = {.program_ = {}, .drop_state_ = drop_state ? 1u : 0u, .reserved_ = 0};

    return SetName(request.program_, name) && (sc_Manage(MANAGEMENT_SWAP_PROGRAM, &request, sizeof(request)) == MANAGEMENT_SUCCESS);
}

LoadAnswer RequestLoad(string_view name, uint32_t kind)
{
    ManagementLoad request = {.program_ = {}, .kind_ = kind, .reserved_ = 0, .reason_ = {}};

    const int result = SetName(request.program_, name) ? sc_Manage(MANAGEMENT_LOAD_PROGRAM, &request, sizeof(request)) : MANAGEMENT_NOT_FOUND;
    const string_view reason = TextOf(request.reason_);

    return {.result_ = result, .reason_ = minstd::fixed_string<127>(reason.data(), reason.length())};
}

#ifdef WITH_TESTS
bool StartProgram(string_view name)
{
    return Manage(name, PROGRAM_ACTION_START);
}

bool StopProgram(string_view name)
{
    return Manage(name, PROGRAM_ACTION_STOP);
}

bool RestartProgram(string_view name)
{
    return Manage(name, PROGRAM_ACTION_RESTART);
}
#endif
