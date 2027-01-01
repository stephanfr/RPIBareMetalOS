// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <atomic>
#include <format>

#include "asm_globals.h"
#include "services/stats_db/system_stats.h"
#include "services/stats_db/user_statistics.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/tasks.h"

//  Loads every FP/SIMD register, spins with interrupts on for 'ticks', and stores what they then hold.  Assembly, as
//      compiled code could use the caller-saved registers.  d8-d15 and FPCR belong to the caller, so they are put back.

asm(R"(
.pushsection .text
.type HoldFPRegisters, %function
HoldFPRegisters:
    stp d8, d9, [sp, #-80]!
    stp d10, d11, [sp, #16]
    stp d12, d13, [sp, #32]
    stp d14, d15, [sp, #48]
    mrs x3, fpcr
    mrs x4, fpsr
    stp x3, x4, [sp, #64]
    add x5, x0, #512
    ldp x6, x7, [x5]
    msr fpcr, x6
    msr fpsr, x7
    ldp q0, q1, [x0, #0]
    ldp q2, q3, [x0, #32]
    ldp q4, q5, [x0, #64]
    ldp q6, q7, [x0, #96]
    ldp q8, q9, [x0, #128]
    ldp q10, q11, [x0, #160]
    ldp q12, q13, [x0, #192]
    ldp q14, q15, [x0, #224]
    ldp q16, q17, [x0, #256]
    ldp q18, q19, [x0, #288]
    ldp q20, q21, [x0, #320]
    ldp q22, q23, [x0, #352]
    ldp q24, q25, [x0, #384]
    ldp q26, q27, [x0, #416]
    ldp q28, q29, [x0, #448]
    ldp q30, q31, [x0, #480]
    mrs x5, cntpct_el0
1:
    mrs x6, cntpct_el0
    sub x6, x6, x5
    cmp x6, x2
    b.lo 1b
    stp q0, q1, [x1, #0]
    stp q2, q3, [x1, #32]
    stp q4, q5, [x1, #64]
    stp q6, q7, [x1, #96]
    stp q8, q9, [x1, #128]
    stp q10, q11, [x1, #160]
    stp q12, q13, [x1, #192]
    stp q14, q15, [x1, #224]
    stp q16, q17, [x1, #256]
    stp q18, q19, [x1, #288]
    stp q20, q21, [x1, #320]
    stp q22, q23, [x1, #352]
    stp q24, q25, [x1, #384]
    stp q26, q27, [x1, #416]
    stp q28, q29, [x1, #448]
    stp q30, q31, [x1, #480]
    mrs x6, fpcr
    mrs x7, fpsr
    add x5, x1, #512
    stp x6, x7, [x5]
    ldp x3, x4, [sp, #64]
    msr fpcr, x3
    msr fpsr, x4
    ldp d10, d11, [sp, #16]
    ldp d12, d13, [sp, #32]
    ldp d14, d15, [sp, #48]
    ldp d8, d9, [sp], #80
    ret
.size HoldFPRegisters, . - HoldFPRegisters
.popsection
)");

//  Blocks through a plain call, with d8-d15 and FPCR holding the image's values: a call must keep them.

asm(R"(
.pushsection .text
.type SwitchHoldingCalleeSaved, %function
SwitchHoldingCalleeSaved:
    stp x29, x30, [sp, #-112]!
    stp x19, x20, [sp, #16]
    stp d8, d9, [sp, #32]
    stp d10, d11, [sp, #48]
    stp d12, d13, [sp, #64]
    stp d14, d15, [sp, #80]
    mrs x2, fpcr
    str x2, [sp, #96]
    mov x19, x1
    ldr d8, [x0, #128]
    ldr d9, [x0, #144]
    ldr d10, [x0, #160]
    ldr d11, [x0, #176]
    ldr d12, [x0, #192]
    ldr d13, [x0, #208]
    ldr d14, [x0, #224]
    ldr d15, [x0, #240]
    add x2, x0, #512
    ldr x3, [x2]
    msr fpcr, x3
    bl FPTestSwitch
    str d8, [x19, #128]
    str d9, [x19, #144]
    str d10, [x19, #160]
    str d11, [x19, #176]
    str d12, [x19, #192]
    str d13, [x19, #208]
    str d14, [x19, #224]
    str d15, [x19, #240]
    mrs x3, fpcr
    add x2, x19, #512
    str x3, [x2]
    ldr x2, [sp, #96]
    msr fpcr, x2
    ldp d14, d15, [sp, #80]
    ldp d12, d13, [sp, #64]
    ldp d10, d11, [sp, #48]
    ldp d8, d9, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #112
    ret
.size SwitchHoldingCalleeSaved, . - SwitchHoldingCalleeSaved
.popsection
)");

namespace cli::commands
{
    const CLITestFPSIMDCommand CLITestFPSIMDCommand::instance;

    namespace fpsimd_test
    {
        using minstd::chrono::milliseconds;

        constexpr uint32_t CHECKERS_PER_CORE = 2;
        constexpr uint32_t MAX_CHECKERS = CHECKERS_PER_CORE * MAX_CORES;
        constexpr uint64_t CHECKER_CASE = 20;               //  hello.bin
        constexpr int64_t CHECKER_REPORT = 0x2000;          //  plus its failure count
        constexpr int64_t CHECKER_REPORT_END = 0x2100;
        constexpr int64_t CHECKER_GO = 2;
        constexpr uint32_t POLL_MS = 10;
        constexpr uint32_t MAX_POLLS = 2000;                //  20 s
        constexpr uint32_t ARITHMETIC_ROUNDS = 1000;
        constexpr uint64_t HOLDS_PER_SECOND = 64;           //  each spans scheduler ticks

        struct alignas(16) FPImage
        {
            uint64_t vectors_[64]; //  v0-v31, two words each
            uint64_t fpcr_;
            uint64_t fpsr_;
        };

        extern "C" void HoldFPRegisters(const FPImage *image, FPImage *seen, uint64_t ticks);
        extern "C" void SwitchHoldingCalleeSaved(const FPImage *image, FPImage *seen);

        //  Blocks directly: a syscall's exception frame would restore the registers and hide a switch that lost them.

        extern "C" void FPTestSwitch()
        {
            task::Task::GetTask().SleepFor(milliseconds(1));
        }

        void FillPattern(FPImage &image, uint64_t seed)
        {
            for (uint32_t i = 0; i < 64; i++)
            {
                image.vectors_[i] = (seed * ((2ULL * i) + 1)) ^ (0x9E3779B97F4A7C15ULL << (i % 8));
            }

            image.fpcr_ = (seed & 3) << 22;     //  the rounding mode
            image.fpsr_ = (seed & 0x1F) | (1ULL << 27);
        }

        bool SameImage(const FPImage &a, const FPImage &b)
        {
            for (uint32_t i = 0; i < 64; i++)
            {
                if (a.vectors_[i] != b.vectors_[i])
                {
                    return false;
                }
            }

            return (a.fpcr_ == b.fpcr_) && (a.fpsr_ == b.fpsr_);
        }

        bool SameCalleeSaved(const FPImage &a, const FPImage &b)
        {
            for (uint32_t d = 8; d < 16; d++)
            {
                if (a.vectors_[2 * d] != b.vectors_[2 * d])
                {
                    return false;
                }
            }

            return a.fpcr_ == b.fpcr_;
        }

        uint32_t Check(CLISessionContext &context, bool passed, const char *failure)
        {
            if (!passed)
            {
                minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

                context << minstd::format(buffer, "  FAIL: {}\n", failure);
            }

            return passed ? 0 : 1;
        }

        uint64_t SumWithSIMD(uint32_t rounds)
        {
            typedef uint32_t FourWords __attribute__((vector_size(16)));

            FourWords totals = {0, 0, 0, 0};

            for (uint32_t i = 1; i <= rounds; i++)
            {
                const FourWords step = {i, 2 * i, 3 * i, 4 * i};

                totals += step;
            }

            return static_cast<uint64_t>(totals[0]) + totals[1] + totals[2] + totals[3];
        }

        uint32_t CheckArithmeticAndFormatting(CLISessionContext &context)
        {
            volatile double half = 0.5;
            volatile double twenty_seven = 27.0;
            double sum = 0.0;

            for (uint32_t i = 1; i <= ARITHMETIC_ROUNDS; i++)
            {
                sum += half * static_cast<double>(i);
            }

            const uint64_t answer = static_cast<uint64_t>(sum * 2.0) + SumWithSIMD(ARITHMETIC_ROUNDS);
            const uint64_t expected = 11 * ((static_cast<uint64_t>(ARITHMETIC_ROUNDS) * (ARITHMETIC_ROUNDS + 1)) / 2);

            minstd::fixed_string<32> text;

            minstd::format(text, "{:.3} {:+8.1}", twenty_seven / 8.0, 2.5f);

            uint32_t failures = Check(context, answer == expected, "the kernel's FP/SIMD arithmetic was wrong");

            failures += Check(context, text == "3.375     +2.5", "a double formatted wrongly");

            if (failures == 0)
            {
                context << "  kernel: FP and SIMD arithmetic and float formatting work\n";
            }

            return failures;
        }

        //  Holds its own values in every register while the tick preempts it, and in d8-d15 and FPCR across a switch.

        class KernelFPChecker : public Runnable
        {
        public:
            void Start(uint64_t seed, uint64_t hold_ticks)
            {
                seed_ = seed;
                hold_ticks_ = hold_ticks;
                stop_.store(false, minstd::memory_order_release);
                rounds_.store(0, minstd::memory_order_relaxed);
                wrong_.store(0, minstd::memory_order_relaxed);
            }

            void Stop()
            {
                stop_.store(true, minstd::memory_order_release);
            }

            uint64_t Rounds() const
            {
                return rounds_.load(minstd::memory_order_relaxed);
            }

            uint64_t Wrong() const
            {
                return wrong_.load(minstd::memory_order_relaxed);
            }

            void Run() override
            {
                FPImage expected;
                FPImage seen;

                FillPattern(expected, seed_);

                while (!stop_.load(minstd::memory_order_acquire))
                {
                    HoldFPRegisters(&expected, &seen, hold_ticks_);

                    if (!SameImage(expected, seen))
                    {
                        wrong_.fetch_add(1, minstd::memory_order_relaxed);
                    }

                    SwitchHoldingCalleeSaved(&expected, &seen);

                    if (!SameCalleeSaved(expected, seen))
                    {
                        wrong_.fetch_add(1, minstd::memory_order_relaxed);
                    }

                    rounds_.fetch_add(1, minstd::memory_order_relaxed);
                    Yield();
                }
            }

        private:
            uint64_t seed_ = 0;
            uint64_t hold_ticks_ = 0;
            minstd::atomic<bool> stop_{false};
            minstd::atomic<uint64_t> rounds_{0};
            minstd::atomic<uint64_t> wrong_{0};
        };

        KernelFPChecker kernel_checkers[MAX_CHECKERS];

        struct Checker
        {
            UUID id_;
            uint32_t process_id_ = 0;
            bool forked_ = false;
            bool reported_ = false;
            int64_t failures_ = 0;
        };

        Checker checkers[MAX_CHECKERS];

        //  Takes the checker's report if it has made one, and tells it to exit.

        void TakeReport(Checker &checker)
        {
            const auto found = system_stats::FindUserStatistic(system_stats::GetSystemStatisticsDB(), checker.process_id_, "hello", "gauge");

            if (!found.Successful())
            {
                return;
            }

            system_stats::UserStatisticHandle gauge = *found;
            const auto value = gauge.Get();

            if (value.Successful() && (*value >= CHECKER_REPORT) && (*value < CHECKER_REPORT_END))
            {
                checker.failures_ = *value - CHECKER_REPORT;
                checker.reported_ = true;
                gauge.Visit([](const system_stats::UserStatistic &stat) { stat.SetValue(CHECKER_GO); });
            }
        }

        //  All of them together: a checker waits only so long for its report to be read.

        void TakeReports(uint32_t count)
        {
            for (uint32_t poll = 0; poll < MAX_POLLS; poll++)
            {
                bool all_reported = true;

                for (uint32_t i = 0; i < count; i++)
                {
                    if (checkers[i].forked_ && !checkers[i].reported_)
                    {
                        TakeReport(checkers[i]);
                        all_reported = all_reported && checkers[i].reported_;
                    }
                }

                if (all_reported)
                {
                    return;
                }

                task::Task::GetTask().SleepFor(milliseconds(POLL_MS));
            }
        }

        //  EL0 and kernel tasks on every core, each holding its own registers across switches, interrupts and syscalls.

        uint32_t CheckTasks(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            minstd::fixed_string<MAX_FILENAME_LENGTH> binary("hello.bin");
            const uint32_t cores = __number_of_cores_available;
            const uint32_t count = cores * CHECKERS_PER_CORE;
            UUID kernel_ids[MAX_CHECKERS];
            uint64_t counter_frequency;
            uint32_t failures = 0;

            asm volatile("mrs %0, cntfrq_el0" : "=r"(counter_frequency));

            for (uint32_t i = 0; i < count; i++)
            {
                kernel_checkers[i].Start(0xA500 + i, counter_frequency / HOLDS_PER_SECOND);

                auto forked = task::GetTaskManager().ForkKernelTask(&kernel_checkers[i], task::TaskDefinition{"FP Kernel Checker", 1, DEFAULT_TASK_STACK_SIZE_IN_BYTES, task::CoreMask(1ULL << (i % cores))});

                failures += Check(context, forked.Successful(), "a kernel checker could not be forked");
                kernel_ids[i] = forked.Successful() ? forked.Value() : UUID();
            }

            for (uint32_t i = 0; i < count; i++)
            {
                const uint64_t seed = 0x5A00 + i;
                auto forked = task::GetTaskManager().ForkServiceTask(binary, CHECKER_CASE | (seed << 8),
                                                                    task::TaskDefinition{"FP Checker", 1, DEFAULT_TASK_STACK_SIZE_IN_BYTES, task::CoreMask(1ULL << (i % cores))});

                checkers[i] = Checker();
                failures += Check(context, forked.Successful(), "a checker could not be forked");

                if (forked.Successful())
                {
                    checkers[i].id_ = forked.Value();
                    checkers[i].forked_ = true;

                    if (auto found = task::GetTaskManager().FindTask(forked.Value()))
                    {
                        checkers[i].process_id_ = static_cast<task::TaskImpl &>(*found).ProcessId();
                    }
                }
            }

            TakeReports(count);

            uint64_t rounds = 0;
            uint64_t wrong = 0;

            for (uint32_t i = 0; i < count; i++)
            {
                kernel_checkers[i].Stop();

                if (auto found = task::GetTaskManager().FindTask(kernel_ids[i]))
                {
                    found->Join();
                }

                rounds += kernel_checkers[i].Rounds();
                wrong += kernel_checkers[i].Wrong();
            }

            for (uint32_t i = 0; i < count; i++)
            {
                if (!checkers[i].forked_)
                {
                    continue;
                }

                if (!checkers[i].reported_ || (checkers[i].failures_ != 0))
                {
                    context << minstd::format(buffer, "  FAIL: checker {}: {}, {} failure(s)\n", i, checkers[i].reported_ ? "reported" : "no report", checkers[i].failures_);
                    failures++;
                }

                if (auto found = task::GetTaskManager().FindTask(checkers[i].id_))
                {
                    found->Join();
                }
            }

            failures += Check(context, rounds > 0, "no kernel checker ran alongside the EL0 tasks");
            failures += Check(context, wrong == 0, "a kernel task's FP/SIMD registers changed");

            if (failures == 0)
            {
                context << minstd::format(buffer, "  kernel: {} tasks on {} cores kept their registers across preemption ({} rounds)\n", count, cores, rounds);
                context << minstd::format(buffer, "  EL0: {} tasks on {} cores started clean and kept their registers\n", count, cores);
            }

            return failures;
        }
    } // namespace fpsimd_test

    void CLITestFPSIMDCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        using namespace fpsimd_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        context << "\ntest fpsimd: FP/SIMD in the kernel, and every task's registers across switches and interrupts\n";

        uint32_t failures = CheckArithmeticAndFormatting(context);

        failures += CheckTasks(context);

        if (failures == 0)
        {
            context << "PASS: fpsimd test\n";
        }
        else
        {
            context << minstd::format(buffer, "FAIL: fpsimd test -- {} failure(s)\n", failures);
        }
    }
} // namespace cli::commands
