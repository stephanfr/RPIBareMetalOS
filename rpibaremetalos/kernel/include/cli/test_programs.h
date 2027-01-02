// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The tests' programs: hello.bin, unsigned or with a record that gives it rights (userland/apps/records), and the test drivers.

#include <string_view>

#include "services/program_file.h"
#include "services/program_manager.h"
#include "services/uuid.h"
#include "task/tasks.h"

namespace cli::commands
{
    struct TestProgram
    {
        minstd::string_view file_;
        ExpectedProgram expected_;          //  without a name for the unsigned one

        bool IsSigned() const
        {
            return !expected_.name_.empty();
        }
    };

    namespace test_programs
    {
        inline constexpr TestProgram UNSIGNED = {.file_ = "hello.bin", .expected_ = {}};

        //  Each may have what its record asks for.

        constexpr TestProgram Driver(minstd::string_view file, minstd::string_view name, const ProgramLimits &most)
        {
            return {.file_ = file, .expected_ = {.name_ = name, .kind_ = ProgramKind::DRIVER, .most_ = most}};
        }

        constexpr TestProgram Application(minstd::string_view file, minstd::string_view name, const ChannelSet &calls = {})
        {
            return {.file_ = file, .expected_ = {.name_ = name, .kind_ = ProgramKind::APPLICATION, .most_ = {.calls_ = calls}}};
        }

        //  In place of the test-echo driver: the kernel doesn't know its channel by a number.

        inline constexpr ProgramLimits SERVES_TEST_ECHO = {.serves_any_other_ = true};

        inline constexpr TestProgram TIMER_OWNER = Driver("tests/timer_owner.exe", "timer-owner", {.devices_ = UserDeviceId::TEST_TIMER});
        inline constexpr TestProgram TIMER_ONLY = Driver("tests/timer_only.exe", "timer-only", {.devices_ = UserDeviceId::TEST_TIMER});

        inline constexpr TestProgram ECHO_CLIENT = Application("tests/echo_client.exe", "echo-client");
        inline constexpr TestProgram ECHO_RESTARTER = Application("tests/echo_restarter.exe", "echo-restarter");
        inline constexpr TestProgram ECHO_SERVER = Driver("tests/echo_server.exe", "echo-server", SERVES_TEST_ECHO);
        inline constexpr TestProgram ECHO_CYCLE = Driver("tests/echo_cycle.exe", "echo-cycle", SERVES_TEST_ECHO);

        inline constexpr TestProgram RING_SERVER = Driver("tests/ring_server.exe", "ring-server", SERVES_TEST_ECHO);
        inline constexpr TestProgram RING_CLIENT = Application("tests/ring_client.exe", "ring-client");
        inline constexpr TestProgram RING_REFUSED = Application("tests/ring_refused.exe", "ring-refused");

        inline constexpr TestProgram SOCKET_CLIENT = Application("tests/socket_client.exe", "socket-client", ChannelId::NETWORK);

        inline constexpr TestProgram SCOPED_ECHO = Application("tests/scoped_echo.exe", "scoped-echo");
        inline constexpr TestProgram SCOPED_FILES = Application("tests/scoped_files.exe", "scoped-files", ChannelId::FILESYSTEM);
        inline constexpr TestProgram SCOPED_ROOT = Application("tests/scoped_root.exe", "scoped-root", ChannelId::FILESYSTEM);
        inline constexpr TestProgram SCOPED_NETWORK = Application("tests/scoped_network.exe", "scoped-network", ChannelId::NETWORK);
    } // namespace test_programs

    //  The test drivers and their channels, which the kernel knows from the files on the card only.  NONE if that has none.

    ProgramId TestEcho();
    ProgramId TestNic();
    ChannelId TestEchoChannel();
    ChannelId TestNicChannel();

    //  What the test-echo driver can be started from, or swapped for, with SetNextProgramFile().

    namespace test_echo_files
    {
        inline constexpr minstd::string_view ALTERED = "tests/test_echo_altered.drv";           //  one byte changed after signing
        inline constexpr minstd::string_view ANOTHER_DRIVERS = "drivers/hw_rng.drv";
        inline constexpr minstd::string_view MISSING = "drivers/no_such_file.drv";
        inline constexpr minstd::string_view FAILING = "tests/test_echo_failing.drv";           //  exits soon after it has taken over
        inline constexpr minstd::string_view NO_DEVICE = "tests/test_echo_no_device.drv";       //  may not use the test timer
        inline constexpr minstd::string_view NO_CHANNEL = "tests/test_echo_no_channel.drv";     //  may not serve test-echo
    } // namespace test_echo_files

    //  'program' must outlive the task, as those above do.  'argument' is hello.c's: a case and its payload.

    ValueResult<task::TaskResultCodes, UUID> ForkTestProgram(const TestProgram &program, unsigned long argument, minstd::string_view task_name);
} // namespace cli::commands
