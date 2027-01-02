// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <optional>
#include <fixed_string>
#include <string_view>

#include "inspection.h"

//  The system's drivers and services by their names in `list drivers` and `list services`.  What is asked for happens after the call, and InspectProgram() tells when.

minstd::optional<ProgramInformation> InspectProgram(minstd::string_view name);

//  False if the program isn't running.  With 'drop_state' its clients lose what it keeps for them.

bool RequestSwap(minstd::string_view name, bool drop_state = false);

//  Takes in and starts a PROGRAM_KIND_* whose file has been copied to the card.  MANAGEMENT_*, and with MANAGEMENT_REFUSED why.

struct LoadAnswer
{
    int result_;
    minstd::fixed_string<127> reason_;
};

LoadAnswer RequestLoad(minstd::string_view name, uint32_t kind);

#ifdef WITH_TESTS

//  False if there is no such driver or service.

bool StartProgram(minstd::string_view name);
bool StopProgram(minstd::string_view name);

//  Kills it, after which it starts again.

bool RestartProgram(minstd::string_view name);

#endif
