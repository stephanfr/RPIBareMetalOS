// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <string_view>

#include "cli/session_context.h"
#include "cli/test_programs.h"
#include "services/uuid.h"

namespace cli::commands
{
    //  A test's program, run as one of the cases of userland/apps/hello.c.  It reports how many of its checks failed, and waits until
    //      Finish() has read that.

    class HelloProgram
    {
    public:
        HelloProgram(CLISessionContext &context, const TestProgram &program, uint32_t test_case, uint64_t payload = 0);

        bool Started() const
        {
            return process_id_ != 0;
        }

        uint32_t ProcessId() const
        {
            return process_id_;
        }

        const UUID &TaskId() const
        {
            return task_id_;
        }

        //  -1 if it never reported.

        int64_t AwaitReport() const;

        //  A statistic of its own, or -1.

        int64_t Read(minstd::string_view name) const;

        void SetGauge(int64_t value) const;

        //  Its last report, after which it exits.

        int64_t Finish() const;

    private:
        CLISessionContext &context_;
        const int64_t report_;
        UUID task_id_;
        uint32_t process_id_ = 0;
    };
} // namespace cli::commands
