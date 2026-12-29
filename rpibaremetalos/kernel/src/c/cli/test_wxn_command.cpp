// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <format>
#include <string_view>

#include "asm_globals.h"
#include "asm_utility.h"
#include "heaps.h"
#include "task/runnable.h"
#include "task/tasks.h"

namespace cli::commands
{
    namespace wxn_test
    {
        constexpr uint32_t RETURN_INSTRUCTION = 0xD65F03C0;

        const uint32_t read_only_return = RETURN_INSTRUCTION;
        uint32_t writable_return = RETURN_INSTRUCTION;

        extern "C" __attribute__((noinline)) void WXNTestReturn()
        {
            asm volatile("");
        }

        //  Runs one access that may fault.  The exception handler skips a faulting store, and returns from a faulting call.

        template <typename Access>
        bool Faults(Access access)
        {
            const uint64_t daif = SaveAndDisableIRQs();

            __device_probe_faulted = 0;
            __device_probe_in_progress = 1;
            asm volatile("dsb sy\n isb" ::: "memory");

            access();
            asm volatile("dsb sy\n isb" ::: "memory");

            const bool faulted = (*const_cast<volatile uint32_t *>(&__device_probe_faulted) != 0);
            __device_probe_in_progress = 0;

            RestoreIRQs(daif);

            return faulted;
        }

        //  Stores what is there already, so nothing changes if the store gets through.

        bool StoreFaults(const void *address)
        {
            const uint32_t value = *static_cast<const volatile uint32_t *>(address);

            return Faults([=]() { asm volatile("str %w0, [%1]" ::"r"(value), "r"(address) : "memory"); });
        }

        //  The address must hold RETURN_INSTRUCTION.  It is made visible to instruction fetch, so that only a permission
        //      can stop it.

        bool CallFaults(const void *address)
        {
            asm volatile("dc cvau, %0\n dsb ish\n ic ivau, %0\n dsb ish\n isb" ::"r"(address) : "memory");

            return Faults([=]() { asm volatile("blr %0" ::"r"(address) : "x30", "memory"); });
        }

        struct Expectation
        {
            minstd::string_view access_;
            bool faults_;
        };

        constexpr Expectation EXPECTATIONS[] = {
            {"a write to the first page of code", true},
            {"a write to the last page of code", true},
            {"a write to the first page of read-only data", true},
            {"a write to the last page of read-only data", true},
            {"a write to writable data", false},
            {"a call to code", false},
            {"a call into read-only data", true},
            {"a call into writable data", true},
            {"a call into the heap", true},
            {"a call into the stack", true},
        };

        constexpr uint32_t EXPECTATION_COUNT = sizeof(EXPECTATIONS) / sizeof(EXPECTATIONS[0]);

        class Checker : public Runnable
        {
        public:
            void Run() override
            {
                uint32_t stack_return = RETURN_INSTRUCTION;
                auto heap_return = make_dynamic_unique<uint32_t>(RETURN_INSTRUCTION);

                const bool faulted[EXPECTATION_COUNT] = {
                    StoreFaults(&__start),
                    StoreFaults(&__text_end - 1),
                    StoreFaults(&__rodata_start),
                    StoreFaults(&__rodata_end - 1),
                    StoreFaults(&writable_return),
                    CallFaults(reinterpret_cast<const void *>(&WXNTestReturn)),
                    CallFaults(&read_only_return),
                    CallFaults(&writable_return),
                    CallFaults(heap_return.get()),
                    CallFaults(&stack_return),
                };

                for (uint32_t i = 0; i < EXPECTATION_COUNT; i++)
                {
                    wrong_ |= (faulted[i] != EXPECTATIONS[i].faults_) ? (1u << i) : 0;
                }

                uint64_t sctlr;
                asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));

                wxn_ = (sctlr & (1ULL << 19)) != 0;
                core_ = GetCoreID();
                ran_ = true;
            }

            uint32_t wrong_ = 0;
            uint32_t core_ = 0;
            bool wxn_ = false;
            bool ran_ = false;
        };

        //  One core at a time: the fault probe's flags are shared.

        uint32_t CheckCore(CLISessionContext &context, uint32_t core)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            Checker checker;
            uint32_t failures = 0;

            auto forked = task::GetTaskManager().ForkKernelTask(&checker, task::TaskDefinition{"WXN Checker", 1, DEFAULT_TASK_STACK_SIZE_IN_BYTES, task::CoreMask(1ULL << core)});

            if (forked.Successful())
            {
                if (auto found = task::GetTaskManager().FindTask(forked.Value()))
                {
                    found->Join();
                }
            }

            if (!checker.ran_ || (checker.core_ != core))
            {
                context << minstd::format(buffer, "  FAIL: core {}: the check did not run there\n", core);
                return 1;
            }

            if (!checker.wxn_)
            {
                context << minstd::format(buffer, "  FAIL: core {}: SCTLR_EL1.WXN is clear\n", core);
                failures++;
            }

            for (uint32_t i = 0; i < EXPECTATION_COUNT; i++)
            {
                if ((checker.wrong_ & (1u << i)) != 0)
                {
                    context << minstd::format(buffer, "  FAIL: core {}: {} {}\n", core, EXPECTATIONS[i].access_, EXPECTATIONS[i].faults_ ? "got through" : "faulted");
                    failures++;
                }
            }

            return failures;
        }
    } // namespace wxn_test

    const CLITestWXNCommand CLITestWXNCommand::instance;

    void CLITestWXNCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
        const uint32_t cores = __number_of_cores_available;
        uint32_t failures = 0;

        context << "\ntest wxn: the kernel cannot change its code or execute its data\n";

        for (uint32_t core = 0; core < cores; core++)
        {
            failures += wxn_test::CheckCore(context, core);
        }

        if (failures == 0)
        {
            context << minstd::format(buffer, "  code and read-only data refused writes, and data refused calls, on {} cores\n", cores);
        }

        context << ((failures == 0) ? "PASS: wxn test\n" : "FAIL: wxn test\n");
    }
} // namespace cli::commands
