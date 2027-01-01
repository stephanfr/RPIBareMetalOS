// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  test bootfile: what the kernel reads files with doesn't notice the filesystem service being restarted between two reads.

#include "cli/test_command.h"

#include <buffer>
#include <bytes>
#include <chrono>
#include <format>
#include <string_view>

#include "devices/physical_timer.h"
#include "filesystem/boot_file.h"
#include "heaps.h"
#include "services/program_manager.h"
#include "task/tasks.h"
#include "uapi/filesystem.h"

namespace cli::commands
{
    const CLITestBootFileCommand CLITestBootFileCommand::instance;

    namespace
    {
        using minstd::chrono::milliseconds;

        constexpr milliseconds POLL(50);
        constexpr milliseconds LIMIT(10000);

        bool RestartService()
        {
            const uint32_t starts = GetProgramStatus(ProgramId::FILESYSTEM).starts;
            const auto deadline = PhysicalTimer::Now() + LIMIT;

            RestartProgram(ProgramId::FILESYSTEM);

            while ((GetProgramStatus(ProgramId::FILESYSTEM).starts == starts) && (PhysicalTimer::Now() < deadline))
            {
                task::Task::GetTask().SleepFor(POLL);
            }

            return GetProgramStatus(ProgramId::FILESYSTEM).starts != starts;
        }

        bool CheckBootFile(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            minstd::heap_buffer<uint8_t> whole(__os_dynamic_heap_resource, FILESYSTEM_DATA_SIZE);
            minstd::heap_buffer<uint8_t> halves(__os_dynamic_heap_resource, FILESYSTEM_DATA_SIZE);
            const minstd::byte_region expected(whole.data(), whole.buffer_size());
            const minstd::byte_region pieces(halves.data(), halves.buffer_size());

            auto file = BootFile::Open(minstd::string_view("hello.bin"));
            const auto missing = BootFile::Open(minstd::string_view("/no_such_file.bin"));

            if (!file || missing || (missing.error() != BootFileResultCode::NOT_FOUND) || (file->Size() > expected.length()) || (file->Size() > pieces.length()))
            {
                context << "  FAIL: a boot file did not open, or a missing one did\n";
                return false;
            }

            const size_t half = file->Size() / 2;
            const auto all = file->Read(0, expected);
            const auto first = file->Read(0, pieces.subregion(0, half));
            const bool restarted = RestartService();
            const auto rest = file->Read(half, pieces.subregion(half));

            if (!restarted || !all || !first || !rest || (*all != file->Size()) || (*first + *rest != *all) ||
                !minstd::equal_bytes(expected.view().first(*all), pieces.view().first(*all)))
            {
                context << "  FAIL: a boot file read across a restart differs\n";
                return false;
            }

            context << minstd::format(buffer, "  a kernel reader's {} bytes are the same across a restart\n", *all);

            return true;
        }
    } // namespace

    void CLITestBootFileCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        context << "\ntest bootfile: a file read by the kernel as the filesystem service restarts\n";
        context << (CheckBootFile(context) ? "PASS: boot file test\n" : "FAIL: boot file test\n");
    }
} // namespace cli::commands
