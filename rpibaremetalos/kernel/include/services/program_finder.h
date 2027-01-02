// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Finds the drivers and services on the card that the kernel doesn't know by itself, by their files in /drivers and /services, and registers
//      them with the program manager.  Everything about one comes from its file, and only after its signature has been checked.

#include <stdint.h>

#include <result>
#include <string_view>

#include "services/program_manager.h"

//  Once, at boot, when the filesystem service serves and before any program from the card starts.  Takes the files in the order of their names, logs
//      why one is refused, and starts those marked to start at boot.  It gives up after a time limit.

void FindProgramsOnCard();

typedef enum class LoadNewProgramResultCodes : uint32_t
{
    SUCCESS = 0,
    NOT_FOUND,
    REFUSED,
} LoadNewProgramResultCodes;

//  A refusal says why, in a literal.

using LoadNewProgramResult = minstd::value_result_with_error_info<LoadNewProgramResultCodes, ProgramId, minstd::string_view>;

//  Registers the program of that name, whose file came to the card later, and doesn't start it.  Waits for the file, so not from the program manager's task.

LoadNewProgramResult LoadNewProgram(minstd::string_view name, ProgramKind kind);

//  The same for a file anywhere on the boot partition, which must still have its program's name.

LoadNewProgramResult LoadNewProgramFile(minstd::string_view path, ProgramKind kind);
