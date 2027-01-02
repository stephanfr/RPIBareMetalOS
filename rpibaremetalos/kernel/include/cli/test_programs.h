// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The tests' programs: hello.bin, unsigned or with a record that gives it rights (userland/apps/records).

#include <string_view>

#include "services/program_file.h"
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

        constexpr TestProgram Application(minstd::string_view file, minstd::string_view name, const ChannelSet &calls)
        {
            return {.file_ = file, .expected_ = {.name_ = name, .kind_ = ProgramKind::APPLICATION, .most_ = {.calls_ = calls}}};
        }

        inline constexpr TestProgram TIMER_OWNER = Driver("tests/timer_owner.exe", "timer-owner", {.devices_ = UserDeviceId::TEST_TIMER, .calls_ = ChannelId::TEST_ECHO});
        inline constexpr TestProgram TIMER_ONLY = Driver("tests/timer_only.exe", "timer-only", {.devices_ = UserDeviceId::TEST_TIMER});

        inline constexpr TestProgram ECHO_CLIENT = Application("tests/echo_client.exe", "echo-client", ChannelId::TEST_ECHO);
        inline constexpr TestProgram ECHO_RESTARTER = Application("tests/echo_restarter.exe", "echo-restarter", ChannelId::TEST_ECHO);
        inline constexpr TestProgram ECHO_SERVER = Driver("tests/echo_server.exe", "echo-server", {.serves_ = ChannelId::TEST_ECHO});
        inline constexpr TestProgram ECHO_CYCLE = Driver("tests/echo_cycle.exe", "echo-cycle", {.serves_ = ChannelId::TEST_ECHO, .calls_ = ChannelId::TEST_ECHO});

        inline constexpr TestProgram RING_SERVER = Driver("tests/ring_server.exe", "ring-server", {.serves_ = ChannelId::TEST_ECHO, .calls_ = ChannelId::TEST_NIC});
        inline constexpr TestProgram RING_CLIENT = Application("tests/ring_client.exe", "ring-client", ChannelSet(ChannelId::TEST_NIC) | ChannelId::TEST_ECHO);
        inline constexpr TestProgram RING_REFUSED = Application("tests/ring_refused.exe", "ring-refused", ChannelSet(ChannelId::TEST_NIC) | ChannelId::TEST_ECHO);

        inline constexpr TestProgram SOCKET_CLIENT = Application("tests/socket_client.exe", "socket-client", ChannelId::NETWORK);

        inline constexpr TestProgram SCOPED_ECHO = Application("tests/scoped_echo.exe", "scoped-echo", ChannelId::TEST_ECHO);
        inline constexpr TestProgram SCOPED_FILES = Application("tests/scoped_files.exe", "scoped-files", ChannelId::FILESYSTEM);
        inline constexpr TestProgram SCOPED_ROOT = Application("tests/scoped_root.exe", "scoped-root", ChannelId::FILESYSTEM);
        inline constexpr TestProgram SCOPED_NETWORK = Application("tests/scoped_network.exe", "scoped-network", ChannelId::NETWORK);
    } // namespace test_programs

    //  'program' must outlive the task, as those above do.  'argument' is hello.c's: a case and its payload.

    ValueResult<task::TaskResultCodes, UUID> ForkTestProgram(const TestProgram &program, unsigned long argument, minstd::string_view task_name);
} // namespace cli::commands
