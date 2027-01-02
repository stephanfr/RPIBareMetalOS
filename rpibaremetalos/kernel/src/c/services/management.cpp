// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/management.h"

#include <array>
#include <buffer>
#include <bytes>
#include <string.h>
#include <string_view>

#include <secret_bytes.h>

#include "cli/kernel_commands.h"
#include "devices/power_manager.h"
#include "devices/wifi_requests.h"
#include "heaps.h"
#include "net/network.h"
#include "platform/hypervisor.h"
#include "services/program_finder.h"
#include "services/program_manager.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/tasks.h"
#include "task/user_access.h"
#include "uapi/management.h"
#include "uapi/system_calls.h"

namespace
{
#ifdef WITH_TESTS
    int StartCommand(const task::TaskImpl &task, uint64_t request, uint64_t length)
    {
        minstd::array<char, MANAGEMENT_COMMAND_MAX> text;

        if ((length == 0) || (length > text.size()))
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        if (!task::CopyToKernelSpaceFromUserSpace(text.data(), request, length))
        {
            return MANAGEMENT_BAD_ADDRESS;
        }

        return cli::StartKernelCommand(minstd::string_view(text.data(), length), task.ID()) ? MANAGEMENT_SUCCESS : MANAGEMENT_BUSY;
    }
#endif

    //  The program's struct at 'request', or why there is none.

    template <typename Request>
    int CopyRequest(Request &copy, uint64_t request, uint64_t length)
    {
        if (length != sizeof(copy))
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        return task::CopyToKernelSpaceFromUserSpace(&copy, request, sizeof(copy)) ? MANAGEMENT_SUCCESS : MANAGEMENT_BAD_ADDRESS;
    }

    template <size_t N>
    minstd::string_view TextOf(const char (&field)[N])
    {
        return minstd::string_view(field, strnlen(field, N));
    }

    int Swap(uint64_t request, uint64_t length)
    {
        ManagementSwap swap;

        if (const int copied = CopyRequest(swap, request, length); copied != MANAGEMENT_SUCCESS)
        {
            return copied;
        }

        if ((swap.drop_state_ > 1) || (swap.reserved_ != 0))
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        const minstd::optional<ProgramId> id = FindProgram(TextOf(swap.program_));

        if (!id)
        {
            return MANAGEMENT_NOT_FOUND;
        }

        return SwapProgram(*id, (swap.drop_state_ != 0) ? SwapState::DROP : SwapState::PASS_ON) ? MANAGEMENT_SUCCESS : MANAGEMENT_NOT_RUNNING;
    }

    //  On the caller's task, which may wait for the filesystem service.

    int Load(uint64_t request, uint64_t length)
    {
        ManagementLoad load;

        if (const int copied = CopyRequest(load, request, length); copied != MANAGEMENT_SUCCESS)
        {
            return copied;
        }

        if (((load.kind_ != PROGRAM_KIND_DRIVER) && (load.kind_ != PROGRAM_KIND_SERVICE)) || (load.reserved_ != 0))
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        const minstd::string_view name = TextOf(load.program_);

        if (FindProgram(name))
        {
            return MANAGEMENT_EXISTS;
        }

        const LoadNewProgramResult loaded = LoadNewProgram(name, static_cast<ProgramKind>(load.kind_));

        if (loaded)
        {
            if (GetProgramStatus(*loaded).state == ProgramState::NO_DEVICE)
            {
                return MANAGEMENT_NO_DEVICE;
            }

            StartProgram(*loaded);

            return MANAGEMENT_SUCCESS;
        }

        if (loaded.result_code() == LoadNewProgramResultCodes::NOT_FOUND)
        {
            return MANAGEMENT_NOT_FOUND;
        }

        const minstd::string_view reason = loaded.error_info().value_or(minstd::string_view());

        memset(load.reason_, 0, sizeof(load.reason_));
        memcpy(load.reason_, reason.data(), minstd::min(reason.length(), sizeof(load.reason_) - 1));

        return task::CopyToUserSpaceFromKernelSpace(request, &load, sizeof(load)) ? MANAGEMENT_REFUSED : MANAGEMENT_BAD_ADDRESS;
    }

#ifdef WITH_TESTS
    int ManageProgram(uint64_t request, uint64_t length)
    {
        ManagementProgram program;

        if (const int copied = CopyRequest(program, request, length); copied != MANAGEMENT_SUCCESS)
        {
            return copied;
        }

        const minstd::optional<ProgramId> id = FindProgram(TextOf(program.program_));

        if (!id)
        {
            return MANAGEMENT_NOT_FOUND;
        }

        if (program.reserved_ != 0)
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        switch (program.action_)
        {
        case PROGRAM_ACTION_START:
            StartProgram(*id);
            return MANAGEMENT_SUCCESS;

        case PROGRAM_ACTION_STOP:
            StopProgram(*id);
            return MANAGEMENT_SUCCESS;

        case PROGRAM_ACTION_RESTART:
            RestartProgram(*id);
            return MANAGEMENT_SUCCESS;

        default:
            return MANAGEMENT_BAD_REQUEST;
        }
    }
#endif

    class HypervisorUpdate : public Runnable
    {
    public:
        explicit HypervisorUpdate(minstd::byte_view image)
            : image_(image)
        {
        }

        void Run() override
        {
            result_ = Hypervisor::LiveUpdate(image_);
        }

        HypervisorUpdateResult Result() const
        {
            return result_;
        }

    private:
        const minstd::byte_view image_;
        HypervisorUpdateResult result_ = HypervisorUpdateResult::INTERNAL_ERROR;
    };

    //  On a task of its own, as the caller's may change core.  The wait isn't one a kill ends, so 'update' outlasts the task.

    int UpdateHypervisor(uint64_t request, uint64_t length)
    {
        if ((length == 0) || (length > HYPERVISOR_UPDATE_MAX))
        {
            return HYPERVISOR_UPDATE_IMAGE_REJECTED;
        }

        minstd::heap_buffer<uint8_t> image(__os_dynamic_heap_resource, length);

        if (image.buffer_size() != length)
        {
            return MANAGEMENT_NO_MEMORY;
        }

        if (!task::CopyToKernelSpaceFromUserSpace(image.data(), request, length))
        {
            return MANAGEMENT_BAD_ADDRESS;
        }

        HypervisorUpdate update(minstd::byte_view(image.data(), length));

        const auto forked = task::GetTaskManager().ForkKernelTask(&update, "HypervisorUpdate");

        if (forked.Failed())
        {
            return HYPERVISOR_UPDATE_FORK_FAILED;
        }

        if (auto task = task::GetTaskManager().FindTask(forked.Value()))
        {
            task->Join();
        }

        return static_cast<int>(update.Result());
    }

    int CodeOf(NetworkResult result)
    {
        switch (result)
        {
        case NetworkResult::SUCCESS:
            return MANAGEMENT_SUCCESS;
        case NetworkResult::NO_SERVICE:
            return MANAGEMENT_NOT_RUNNING;
        case NetworkResult::NOT_CONFIGURED:
            return MANAGEMENT_NOT_FOUND;
        case NetworkResult::NO_MEMORY:
            return MANAGEMENT_NO_MEMORY;
        default:
            return -static_cast<int>(result);
        }
    }

    int ConfigureNetwork(uint64_t request, uint64_t length)
    {
        ManagementNetwork network;

        if (const int copied = CopyRequest(network, request, length); copied != MANAGEMENT_SUCCESS)
        {
            return copied;
        }

        return CodeOf(ConfigureNetworkInterface(TextOf(network.interface_), network.configuration_));
    }

    int TraceNetwork(uint64_t request, uint64_t length)
    {
        ManagementNetwork network;

        if (const int copied = CopyRequest(network, request, length); copied != MANAGEMENT_SUCCESS)
        {
            return copied;
        }

        return CodeOf(StartTrace(TextOf(network.interface_)));
    }

    int ManageWiFi(const task::TaskImpl &task, uint64_t request, uint64_t length)
    {
        ManagementWiFi wifi;
        int result = CopyRequest(wifi, request, length);

        if (result == MANAGEMENT_SUCCESS)
        {
            result = RequestWiFi(wifi, task.ID());
        }

        minimalcrypto::wipe(wifi);

        return result;
    }
} // namespace

int Manage(const task::TaskImpl &task, uint32_t operation, uint64_t request, uint64_t length)
{
    const minstd::optional<SystemGroup> group = GroupOfOperation(operation);

    if (!group)
    {
        return MANAGEMENT_BAD_REQUEST;
    }

    if (!task.Grants().Allows(*group))
    {
        return SYS_NOT_PERMITTED;
    }

    switch (operation)
    {
    case MANAGEMENT_HALT:
        PowerManager().Halt();
        return MANAGEMENT_SUCCESS;

    case MANAGEMENT_REBOOT:
        PowerManager().Reboot();
        return MANAGEMENT_SUCCESS;

    case MANAGEMENT_SWAP_PROGRAM:
        return Swap(request, length);

    case MANAGEMENT_LOAD_PROGRAM:
        return Load(request, length);

    case MANAGEMENT_UPDATE_HYPERVISOR:
        return UpdateHypervisor(request, length);

    case MANAGEMENT_CONFIGURE_NETWORK:
        return ConfigureNetwork(request, length);

    case MANAGEMENT_TRACE_NETWORK:
        return TraceNetwork(request, length);

    case MANAGEMENT_WIFI:
        return ManageWiFi(task, request, length);

#ifdef WITH_TESTS
    case MANAGEMENT_START_COMMAND:
        return StartCommand(task, request, length);

    case MANAGEMENT_COMMAND_RUNNING:
        return cli::KernelCommandRunning(task.ID()) ? 1 : 0;

    case MANAGEMENT_PROGRAM:
        return ManageProgram(request, length);
#endif

    default:
        return MANAGEMENT_BAD_REQUEST;
    }
}
