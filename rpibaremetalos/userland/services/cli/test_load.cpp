// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Drivers copied to the card while the system runs: a genuine one is loaded and serves, and the others are refused, each for its reason.

#include <format>
#include <string_view>

#include "channel_handle.h"
#include "commands.h"
#include "inspect.h"
#include "management.h"
#include "program_control.h"
#include "program_record.h"
#include "test_file_client.h"
#include "test_support.h"

namespace
{
    using minstd::string_view;

    constexpr uint64_t START_LIMIT_US = 15000000;
    constexpr uint64_t POLL_US = 20000;
    constexpr uint64_t CALL_TIMEOUT_US = 2000000;

    constexpr string_view LATE = "test-late";

    using path_type = minstd::fixed_string<128>;

    //  Over whatever is there.

    bool Copy(TestFileClient &client, string_view from, string_view to)
    {
        client.Change(FILESYSTEM_DELETE_FILE, to);

        const FileAnswer source = client.Open(from);
        const FileAnswer target = client.Open(to, FILESYSTEM_OPEN_WRITE | FILESYSTEM_OPEN_CREATE);

        bool copied = source.Gave(FILESYSTEM_SUCCESS) && target.Gave(FILESYSTEM_SUCCESS);

        for (uint64_t offset = 0; copied && (offset < source.reply_.size); offset += FILESYSTEM_DATA_SIZE)
        {
            const FileAnswer read = client.Read(source.reply_.handle, offset, FILESYSTEM_DATA_SIZE);

            copied = read.Gave(FILESYSTEM_SUCCESS) && client.Write(target.reply_.handle, offset, static_cast<uint32_t>(read.data_length_)).Gave(FILESYSTEM_SUCCESS);
        }

        client.Close(source.reply_.handle);
        client.Close(target.reply_.handle);

        return copied;
    }

    struct BadFile
    {
        string_view source_;            //  in /tests
        string_view file_;              //  in /drivers
        string_view name_;              //  that it is loaded by
        string_view reason_;
    };

    constexpr BadFile BAD_FILES[] = {
        {"test_late_altered.drv", "test_altered.drv", "test-altered", "not signed by a key this kernel trusts"},
        {"test_late.drv", "test_renamed.drv", "test-renamed", "its name isn't that of its file"},
        {"echo_client.exe", "echo_client.drv", "echo-client", "for another kind of program"},
        {"test_takes_channel.drv", "test_takes_channel.drv", "test-takes-channel", "another program serves its channel"},
        {"test_takes_system.drv", "test_takes_system.drv", "test-takes-system", "asks for a device, a channel, a right or more heap than this program may have"},
        {"test_takes_device.drv", "test_takes_device.drv", "test-takes-device", "another program has its device"}};

    void CheckRefused(TestRun &run, TestFileClient &client)
    {
        line_buffer line;
        const uint32_t failures = run.Failures();

        for (const BadFile &bad : BAD_FILES)
        {
            path_type from;
            path_type to;

            minstd::format(from, "/tests/{}", bad.source_);
            minstd::format(to, "/drivers/{}", bad.file_);

            if (!Copy(client, from, to))
            {
                run.Fail(minstd::format(line, "{} could not be copied", bad.source_));
            }
            else
            {
                const LoadAnswer answer = RequestLoad(bad.name_, PROGRAM_KIND_DRIVER);

                if ((answer.result_ != MANAGEMENT_REFUSED) || (answer.reason_ != bad.reason_) || InspectProgram(bad.name_))
                {
                    run.Fail(minstd::format(line, "{} was not refused as it should be: {}, '{}'", bad.file_, answer.result_, answer.reason_));
                }
            }

            client.Change(FILESYSTEM_DELETE_FILE, to);
        }

        run.Check(RequestLoad("no-such-driver", PROGRAM_KIND_DRIVER).result_ == MANAGEMENT_NOT_FOUND, "a driver without a file was loaded");
        run.Check(RequestLoad("sd-card", PROGRAM_KIND_DRIVER).result_ == MANAGEMENT_EXISTS, "one of the system's drivers was loaded again");
        run.Check(RequestLoad(LATE, PROGRAM_KIND_APPLICATION).result_ == MANAGEMENT_BAD_REQUEST, "an application was loaded as a driver");

        if (run.Failures() == failures)
        {
            run << "  files that are altered, misnamed or of another kind, or that take a channel or device, refused\n";
        }
    }

    bool AwaitState(string_view state)
    {
        for (uint64_t waited = 0; waited < START_LIMIT_US; waited += POLL_US)
        {
            const minstd::optional<ProgramInformation> program = InspectProgram(LATE);

            if (program && (TextOf(program->state_) == state))
            {
                return true;
            }

            AwaitEvent(POLL_US);
        }

        return false;
    }

    bool Echoes(uint32_t channel)
    {
        constexpr uint64_t SENT = 0x123456789ABCDEF0;

        uint64_t received = 0;
        ChannelClientCall call = {.request = &SENT,
                                  .request_length = sizeof(SENT),
                                  .reply = &received,
                                  .reply_capacity = sizeof(received),
                                  .timeout_microseconds = CALL_TIMEOUT_US};

        return (sc_ChannelCall(channel, &call) == CHANNEL_SUCCESS) && (received == SENT);
    }

    void CheckLoaded(TestRun &run, TestFileClient &client)
    {
        constexpr string_view CARD_FILE = "/drivers/test_late.drv";

        const uint32_t failures = run.Failures();
        const bool known = InspectProgram(LATE).has_value();        //  from an earlier run of this test
        uint32_t channel = 0;
        uint64_t data_size = 0;

        if (!known)
        {
            run.Check(sc_ChannelConnect(CHANNEL_NAME_TEST_LATE, &channel, &data_size) == CHANNEL_NO_SERVER, "a channel without a driver was there");
        }

        run.Check(Copy(client, "/tests/test_late.drv", CARD_FILE), "the driver could not be copied");

        const int expected = known ? MANAGEMENT_EXISTS : MANAGEMENT_SUCCESS;

        run.Check(RequestLoad(LATE, PROGRAM_KIND_DRIVER).result_ == expected, "the driver was not loaded");

        if (known)
        {
            StartProgram(LATE);
        }

        if (run.Check(AwaitState("running"), "the driver didn't start") &&
            run.Check((sc_ChannelConnect(CHANNEL_NAME_TEST_LATE, &channel, &data_size) == CHANNEL_SUCCESS) && (data_size == TEST_LATE_DATA_SIZE),
                      "its channel isn't there, or has another data size"))
        {
            run.Check(Echoes(channel), "the driver didn't answer");
            run.Check(RequestLoad(LATE, PROGRAM_KIND_DRIVER).result_ == MANAGEMENT_EXISTS, "a driver that runs was loaded again");

            const minstd::optional<ProgramInformation> before = InspectProgram(LATE);

            run.Check(RequestSwap(LATE), "the driver could not be swapped");

            minstd::optional<ProgramInformation> after = before;

            for (uint64_t waited = 0; (waited < START_LIMIT_US) && (after->swaps_ + after->failed_swaps_ == before->swaps_ + before->failed_swaps_); waited += POLL_US)
            {
                AwaitEvent(POLL_US);
                after = InspectProgram(LATE);
            }

            run.Check((after->swaps_ == before->swaps_ + 1) && Echoes(channel), "the driver was not swapped, or didn't answer after that");
        }

        StopProgram(LATE);
        run.Check(AwaitState("stopped"), "the driver didn't stop");
        run.Check(client.Change(FILESYSTEM_DELETE_FILE, CARD_FILE).Gave(FILESYSTEM_SUCCESS), "the driver's file could not be deleted");

        if (run.Failures() == failures)
        {
            run << "  a driver copied to the card: loaded, called, swapped and stopped\n";
        }
    }
} // namespace

void TestLoad(cli::CommandParser &, Session &session)
{
    TestRun run(session);

    auto data = dynamic_new<TestFileClient::data_type>();

    if (run.Check(static_cast<bool>(data), "no memory for the test"))
    {
        TestFileClient client(*data);

        CheckRefused(run, client);
        CheckLoaded(run, client);
    }

    run.End("load test");
}
