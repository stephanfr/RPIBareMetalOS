// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "task/service_task_impl.h"

#include "devices/log.h"
#include "services/stats_db/user_statistics.h"
#include "task/channels.h"
#include "task/user_binary_loader.h"

namespace task
{
    void ServiceTaskImpl::Exit()
    {
        NotifyChannelServerExiting(ProcessId());

        TaskImpl::Exit();
    }

    ValueResult<TaskResultCodes, uint64_t> ServiceTaskImpl::LoadBinary(const minstd::string &path, AddressSpace &address_space)
    {
        if (!ProgramToRun().has_value())
        {
            return LoadUserBinary(path, address_space, ProcessId(), user_statistics_);
        }

        KeptProgramFilePointer file;
        minstd::byte_view bytes = KeptProgramFileBytes();
        TaskResultCodes result = TaskResultCodes::SUCCESS;

        if (bytes.empty())
        {
            ProgramFileReadResult read = ReadProgramFile(path);

            result = read.result_code();

            if (read)
            {
                file = minstd::move(*read);
                bytes = file->bytes();
            }
        }

        const auto loaded = (result == TaskResultCodes::SUCCESS) ? LoadProgram(path, bytes, ProgramToRun()->get(), address_space, ProcessId(), user_statistics_)
                                                                 : ValueResult<TaskResultCodes, LoadedProgram>::Failure(result);

        if (loaded.Failed())
        {
            switch (loaded.ResultCode())
            {
            case TaskResultCodes::PROGRAM_REFUSED:
            case TaskResultCodes::USER_BINARY_NOT_FOUND:
            case TaskResultCodes::USER_BINARY_MALFORMED:
                NotifyProgramRefused(*this);
                break;

            default:
                break;
            }

            return ValueResult<TaskResultCodes, uint64_t>::Failure(loaded.ResultCode());
        }

        if (!MakeChannelStates() || !Grant(loaded.Value().grants_))
        {
            return ValueResult<TaskResultCodes, uint64_t>::Failure(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
        }

        if (file)
        {
            OfferProgramFile(minstd::move(file));
            NotifyProgramLoaded();
        }

        return ValueResult<TaskResultCodes, uint64_t>::Success(loaded.Value().entry_);
    }

    void ServiceTaskImpl::ReleaseResourcesAfterAddressSpace()
    {
        if (user_statistics_ == nullptr)
        {
            return;
        }

        if (system_stats::RetireUserStatisticsRegion(user_statistics_) != system_stats::SystemStatisticsDB::StatsDBResultCodes::SUCCESS)
        {
            LogWarning("Task '%s': statistics could not be removed; their memory is kept\n", Name().c_str());
        }

        user_statistics_ = nullptr;
    }

    void ServiceTaskImpl::Destroy()
    {
        dynamic_delete(this);
    }
} // namespace task
