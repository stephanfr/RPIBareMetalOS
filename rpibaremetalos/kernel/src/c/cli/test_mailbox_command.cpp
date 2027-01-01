// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <chrono>
#include <format>

#include "asm_utility.h"
#include "devices/physical_timer.h"
#include "heaps.h"
#include "hypervisor_config.h"
#include "platform/gpu_mailbox.h"
#include "platform/hypervisor.h"
#include "platform/memory_model.h"

namespace cli::commands
{
    namespace mailbox_test
    {
        constexpr uint32_t SAMPLES = 32;
        constexpr uint32_t MESSAGE_WORDS = 32;
        constexpr size_t MESSAGE_SIZE = MESSAGE_WORDS * 4;

        constexpr uint32_t TAG_FIRMWARE_VERSION = 0x00000001;
        constexpr uint32_t TAG_BOARD_REVISION = 0x00010002;
        constexpr uint32_t TAG_CLOCK_RATE = 0x00030002;
        constexpr uint32_t TAG_ALLOCATE_MEMORY = 0x0003000C; //  EL2 refuses it, after all its work but the exchange

        struct Pattern
        {
            minstd::string_view name_;
            uint32_t tag_;
            uint32_t tag_count_;
            uint32_t gap_us_;
            uint32_t gap_step_us_; //  added once more before each sample, so the sends drift across a firmware tick
            int64_t expected_;
        };

        //  A fixed delay gives the same time whatever the gap; a firmware that looks at its mailbox on a tick gives times
        //      spread over the tick once the gaps drift.

        constexpr Pattern PATTERNS[] = {
            {"refused by EL2, never sent", TAG_ALLOCATE_MEMORY, 1, 0, 0, HVC_INVALID_PARAMETER},
            {"board revision, back to back", TAG_BOARD_REVISION, 1, 0, 0, HVC_SUCCESS},
            {"board revision, drifting gaps", TAG_BOARD_REVISION, 1, 1000, 137, HVC_SUCCESS},
            {"board revision, 50 ms apart", TAG_BOARD_REVISION, 1, 50000, 0, HVC_SUCCESS},
            {"firmware version, back to back", TAG_FIRMWARE_VERSION, 1, 0, 0, HVC_SUCCESS},
            {"clock rate, back to back", TAG_CLOCK_RATE, 1, 0, 0, HVC_SUCCESS},
            {"five board revisions in one message", TAG_BOARD_REVISION, 5, 0, 0, HVC_SUCCESS},
        };

        void BuildMessage(volatile uint32_t *message, uint32_t tag, uint32_t tag_count)
        {
            uint32_t words = 2;

            for (uint32_t i = 0; i < tag_count; i++)
            {
                message[words++] = tag;
                message[words++] = 8;
                message[words++] = 0;
                message[words++] = 2; //  the UART's clock, for the clock rate
                message[words++] = 0;
            }

            message[words++] = 0;
            message[0] = words * 4;
            message[1] = 0;

            CleanAndInvalidateToPointOfCoherency(reinterpret_cast<uintptr_t>(message), MESSAGE_SIZE);
        }

        int64_t MicrosecondsSince(minstd::chrono::time_point<minstd::chrono::nanoseconds> start)
        {
            return minstd::chrono::duration_cast<minstd::chrono::microseconds>(PhysicalTimer::Now() - start).count();
        }

        //  The firmware's build time, in seconds since 1970: what `date -u -d @N` turns into a date.

        uint32_t ReportFirmwareVersion(CLISessionContext &context, volatile uint32_t *message)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            BuildMessage(message, TAG_FIRMWARE_VERSION, 1);

            const uint32_t size = message[0];

            CleanAndInvalidateToPointOfCoherency(reinterpret_cast<uintptr_t>(message), MESSAGE_SIZE);

            const int64_t result = Hypervisor::MailboxCall(KernelVirtualAddressToPhysical(reinterpret_cast<uint64_t>(message)), size);

            CleanAndInvalidateToPointOfCoherency(reinterpret_cast<uintptr_t>(message), MESSAGE_SIZE);

            if (result != HVC_SUCCESS)
            {
                context << minstd::format(buffer, "  FAIL: the firmware version: {}\n", result);
                return 1;
            }

            context << minstd::format(buffer, "  firmware version {}\n", static_cast<uint32_t>(message[5]));

            return 0;
        }

        uint32_t Measure(CLISessionContext &context, volatile uint32_t *message, const Pattern &pattern)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            const uint64_t physical = KernelVirtualAddressToPhysical(reinterpret_cast<uint64_t>(message));

            int64_t times[SAMPLES];
            uint32_t failures = 0;

            for (uint32_t i = 0; i < SAMPLES; i++)
            {
                BuildMessage(message, pattern.tag_, pattern.tag_count_);

                const uint32_t size = message[0];

                CleanAndInvalidateToPointOfCoherency(reinterpret_cast<uintptr_t>(message), MESSAGE_SIZE);

                if (pattern.gap_us_ != 0)
                {
                    PhysicalTimer::Wait(minstd::chrono::microseconds(pattern.gap_us_ + i * pattern.gap_step_us_));
                }

                const auto start = PhysicalTimer::Now();
                const int64_t result = Hypervisor::MailboxCall(physical, size);
                const int64_t elapsed = MicrosecondsSince(start);

                uint32_t slot = i;

                for (; (slot > 0) && (times[slot - 1] > elapsed); slot--)
                {
                    times[slot] = times[slot - 1];
                }

                times[slot] = elapsed;
                failures += (result == pattern.expected_) ? 0 : 1;
            }

            context << minstd::format(buffer, "  {}: {} / {} / {} us\n", pattern.name_, times[0], times[SAMPLES / 2], times[SAMPLES - 1]);

            if (failures != 0)
            {
                context << minstd::format(buffer, "  FAIL: {} of {} calls didn't return {}\n", failures, SAMPLES, pattern.expected_);
            }

            return failures;
        }

        void ReportDirectCalls(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            context << "  sent straight from the kernel at boot, before EL2 took the mailbox:";

            for (uint32_t i = 0; i < GPUMailbox::DirectCallCount(); i++)
            {
                context << minstd::format(buffer, " {}", GPUMailbox::DirectCallMicroseconds(i));
            }

            context << " us\n";
        }
    } // namespace mailbox_test

    const CLITestMailboxCommand CLITestMailboxCommand::instance;

    void CLITestMailboxCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        using namespace mailbox_test;

        context << "\ntest mailbox: how long the VideoCore takes to answer (fastest / median / slowest)\n";

        volatile uint32_t *message = static_cast<volatile uint32_t *>(__os_dynamic_heap_resource.allocate(MESSAGE_SIZE, 64));

        if (message == nullptr)
        {
            context << "FAIL: mailbox test: no memory for the message\n";
            return;
        }

        uint32_t failures = 0;

        failures += ReportFirmwareVersion(context, message);
        ReportDirectCalls(context);

        for (const Pattern &pattern : PATTERNS)
        {
            failures += Measure(context, message, pattern);
        }

        __os_dynamic_heap_resource.deallocate(const_cast<uint32_t *>(message), MESSAGE_SIZE, 64);

        context << ((failures == 0) ? "PASS: mailbox test\n" : "FAIL: mailbox test\n");
    }
} // namespace cli::commands
