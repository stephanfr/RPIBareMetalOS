// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  test scopes: programs that may use only a part of what a server offers, by the attributes of their records.  The programs themselves
//      check what they are refused (userland/apps/hello.c).

#include "cli/test_command.h"

#include <format>

#include "cli/hello_program.h"
#include "cli/test_session.h"
#include "services/program_manager.h"
#include "task/channels.h"

namespace cli::commands
{
    const CLITestScopesCommand CLITestScopesCommand::instance;

    namespace scopes_test
    {
        using minstd::chrono::milliseconds;

        constexpr uint32_t ECHO_CASE = 32;
        constexpr int64_t EXPECT_REFUSED = 3;
        constexpr int64_t EXPECT_ALLOWED = 4;
        constexpr int64_t STOP = 5;

        constexpr uint32_t FILES_CASE = 33;
        constexpr uint64_t FOLDERS = 0;
        constexpr uint64_t ROOT = 1;

        constexpr uint32_t NETWORK_CASE = 34;

        constexpr uint8_t ECHO_OP_SCOPES = 13;
        constexpr milliseconds CALL_TIMEOUT(1000);

        //  A request of the kernel's own: its driver is told so, rather than given any scopes.

        void CheckKernelsRequest(Session &session)
        {
            const uint8_t request = ECHO_OP_SCOPES;
            int32_t reply[2] = {};
            size_t length = 0;

            const int result = GetChannel(ChannelId::TEST_ECHO).Call(&request, sizeof(request), reinterpret_cast<uint8_t *>(reply), sizeof(reply), length, CALL_TIMEOUT);

            session.Check((result == CHANNEL_SUCCESS) && (length == sizeof(reply)) && (reply[0] == CHANNEL_FROM_KERNEL) && (reply[1] == 0),
                          "a driver did not learn that a request was the kernel's");
        }

        //  A client whose server is replaced by a version that doesn't know the client's attribute, and by the first version again.

        void CheckSwaps(Session &session)
        {
            const uint32_t failures = session.failures;

            StartProgram(ProgramId::TEST_ECHO);

            if (!session.Check(Await([]() { return GetChannel(ChannelId::TEST_ECHO).Server() != 0; }), "the test-echo driver did not start"))
            {
                return;
            }

            CheckKernelsRequest(session);

            const HelloProgram client(session.context, test_programs::SCOPED_ECHO, ECHO_CASE);

            session.Check(client.AwaitReport() == 0, "a client's driver was not given its scopes");

            SetTestEchoFile(TestEchoFile::NO_DEVICE);
            session.Check(Swap(ProgramId::TEST_ECHO), "the driver was not swapped for one without the attribute");
            client.SetGauge(EXPECT_REFUSED);
            session.Check(client.AwaitReport() == 0, "a driver was sent a request limited by an attribute it doesn't know");

            session.Check(Swap(ProgramId::TEST_ECHO), "the driver was not swapped back");
            client.SetGauge(EXPECT_ALLOWED);
            session.Check(client.AwaitReport() == 0, "a client could not go on once its driver knew its attribute again");

            client.SetGauge(STOP);
            session.Check(client.Finish() == 0, "the client of the test-echo driver failed");

            StopProgram(ProgramId::TEST_ECHO);
            session.Check(Await([]() { return GetChannel(ChannelId::TEST_ECHO).Server() == 0; }), "the test-echo driver didn't stop");

            if (session.failures == failures)
            {
                session.context << "  a driver: given its client's scopes, and sent nothing while it did not know their attribute\n";
            }
        }

        void CheckFiles(Session &session)
        {
            const uint32_t failures = session.failures;

            session.Check(HelloProgram(session.context, test_programs::SCOPED_FILES, FILES_CASE, FOLDERS).Finish() == 0, "a program with two folders failed");
            session.Check(HelloProgram(session.context, test_programs::SCOPED_ROOT, FILES_CASE, ROOT).Finish() == 0, "a program without the system's files failed");

            if (session.failures == failures)
            {
                session.context << "  files: kept to its folders, by any name, and from the system's files\n";
            }
        }

        void CheckNetwork(Session &session)
        {
            if (session.Check(HelloProgram(session.context, test_programs::SCOPED_NETWORK, NETWORK_CASE).Finish() == 0, "a program with one port failed"))
            {
                session.context << "  network: kept to its port and the interfaces' status\n";
            }
        }
    } // namespace scopes_test

    void CLITestScopesCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        using namespace scopes_test;

        minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

        context << "\ntest scopes: programs with a part of what a driver or service offers\n";

        Session session{context, 0};

        CheckSwaps(session);
        CheckFiles(session);
        CheckNetwork(session);

        if (session.failures == 0)
        {
            context << "PASS: scopes test\n";
        }
        else
        {
            context << minstd::format(buffer, "FAIL: scopes test -- {} check(s) failed\n", session.failures);
        }
    }
} // namespace cli::commands
