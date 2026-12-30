// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The commands that run in the kernel: the command line, a program (userland/services/cli), passes on those it doesn't have.  They run
//      one at a time on a task of their own, so one goes on if the command line is restarted meanwhile, as `test cli` does.

#include <string_view>

#include "services/uuid.h"

namespace cli
{
    //  Once, at boot, before the command line starts.

    bool StartKernelCommands();

    //  False if one is running.  'starter' is told of its end with EVENT_COMMAND_FINISHED.

    bool StartKernelCommand(minstd::string_view text, const UUID &starter);

    //  If one is, 'asker' is told of its end, in place of the task that would have been.

    bool KernelCommandRunning(const UUID &asker);
} // namespace cli
