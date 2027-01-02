// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/hello_program.h"

#include <chrono>

#include "devices/physical_timer.h"
#include "platform/platform_info.h"
#include "services/stats_db/system_stats.h"
#include "services/stats_db/user_statistics.h"
#include "task/task_impl.h"
#include "task/task_manager_impl.h"
#include "task/tasks.h"

namespace cli::commands
{
    namespace
    {
        constexpr uint32_t POLL_MS = 10;
        constexpr uint32_t MAX_POLLS = 1500;    //  15 s
        constexpr int64_t GO = 2;

        //  Case 26 reports 0x2600 + its failures: the case's decimal digits.

        constexpr int64_t ReportOf(uint32_t test_case)
        {
            return static_cast<int64_t>(((test_case / 10) << 12) | ((test_case % 10) << 8));
        }

        ProgramId ProgramNamed(minstd::string_view name)
        {
            const minstd::optional<ProgramId> id = FindProgram(name);

            return id ? *id : ProgramId::NONE;
        }

        ChannelId ChannelNamed(minstd::string_view name)
        {
            const minstd::optional<ChannelId> id = FindChannel(name);

            return id ? *id : ChannelId::NONE;
        }
    } // namespace

    ProgramId TestEcho()
    {
        return ProgramNamed("test-echo");
    }

    ProgramId TestNic()
    {
        return ProgramNamed("test-nic");
    }

    ChannelId TestEchoChannel()
    {
        return ChannelNamed(CHANNEL_NAME_TEST_ECHO);
    }

    ChannelId TestNicChannel()
    {
        return ChannelNamed(CHANNEL_NAME_TEST_NIC);
    }

    ValueResult<task::TaskResultCodes, UUID> ForkTestProgram(const TestProgram &program, unsigned long argument, minstd::string_view task_name)
    {
        const minstd::fixed_string<MAX_FILENAME_LENGTH> file(program.file_.data(), program.file_.length());
        const task::TaskDefinition definition{task_name.data()};
        task::TaskManager &tasks = task::GetTaskManager();

        return program.IsSigned() ? tasks.ForkProgramTask(file, argument, definition, program.expected_) : tasks.ForkServiceTask(file, argument, definition);
    }

    HelloProgram::HelloProgram(CLISessionContext &context, const TestProgram &program, uint32_t test_case, uint64_t payload)
        : context_(context),
          report_(ReportOf(test_case))
    {
        auto forked = ForkTestProgram(program, test_case | (payload << 8), program.IsSigned() ? program.expected_.name_ : program.file_);

        if (!forked.Successful())
        {
            return;
        }

        task_id_ = forked.Value();

        auto task = task::GetTaskManager().FindTask(task_id_);

        process_id_ = task.has_value() ? static_cast<task::TaskImpl &>(*task).ProcessId() : 0;
    }

    int64_t HelloProgram::AwaitReport() const
    {
        for (uint32_t poll = 0; poll < MAX_POLLS; poll++)
        {
            const int64_t value = Read("gauge");

            if ((value & ~int64_t{0xFF}) == report_)
            {
                return value - report_;
            }

            task::Task::GetTask().SleepFor(milliseconds(POLL_MS));
        }

        return -1;
    }

    int64_t HelloProgram::Read(minstd::string_view name) const
    {
        const auto found = system_stats::FindUserStatistic(system_stats::GetSystemStatisticsDB(), process_id_, "hello", name.data());

        if (!found.Successful())
        {
            return -1;
        }

        system_stats::UserStatisticHandle handle = *found;
        const auto value = handle.Get();

        return value.Successful() ? *value : -1;
    }

    void HelloProgram::SetGauge(int64_t value) const
    {
        auto found = system_stats::FindUserStatistic(system_stats::GetSystemStatisticsDB(), process_id_, "hello", "gauge");

        if (found.Successful())
        {
            found->Visit([value](const system_stats::UserStatistic &statistic) { statistic.SetValue(value); });
        }
    }

    int64_t HelloProgram::Finish() const
    {
        const int64_t failures = AwaitReport();

        SetGauge(GO);

        auto task = task::GetTaskManager().FindTask(task_id_);

        if (task.has_value())
        {
            task->Join();
        }

        return failures;
    }
} // namespace cli::commands
