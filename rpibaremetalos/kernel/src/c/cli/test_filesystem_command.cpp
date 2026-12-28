// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <array>
#include <atomic>
#include <chrono>
#include <fixed_string>
#include <format>
#include <string_view>

#include "devices/physical_timer.h"
#include "filesystem/boot_file.h"
#include "heaps.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/tasks.h"
#include "uapi/filesystem.h"

namespace cli::commands
{
    const CLITestFilesystemCommand CLITestFilesystemCommand::instance;

    namespace filesystem_test
    {
        using minstd::chrono::duration_cast;
        using minstd::chrono::microseconds;
        using minstd::chrono::milliseconds;

        using line_buffer = minstd::fixed_string<MAX_CLI_COMMAND_LENGTH>;

        constexpr microseconds CALL_TIMEOUT(30000000);
        constexpr milliseconds POLL(50);
        constexpr milliseconds LIMIT(10000);

        struct Answer
        {
            int channel_ = CHANNEL_NOT_FOUND;
            FilesystemReply reply_ = {};
            size_t data_length_ = 0;

            bool Gave(int32_t result) const
            {
                return (channel_ == CHANNEL_SUCCESS) && (reply_.result == result) && (data_length_ == reply_.length);
            }
        };

        //  The service's client, with a buffer of its own for the answers' data.

        class Client
        {
        public:
            using data_type = minstd::array<uint8_t, FILESYSTEM_DATA_SIZE>;

            explicit Client(data_type &data)
                : data_(data)
            {
            }

            data_type &Data()
            {
                return data_;
            }

            Answer Volume(uint32_t volume)
            {
                return Ask({.operation = FILESYSTEM_VOLUME, .volume = volume});
            }

            Answer Open(minstd::string_view path, uint32_t flags = 0, uint32_t volume = FILESYSTEM_BOOT_VOLUME)
            {
                return AskAbout(path, {.operation = FILESYSTEM_OPEN, .volume = volume, .flags = flags});
            }

            Answer List(minstd::string_view path, uint64_t first)
            {
                return AskAbout(path, {.operation = FILESYSTEM_LIST, .volume = FILESYSTEM_BOOT_VOLUME, .offset = first});
            }

            Answer Read(uint64_t handle, uint64_t offset, uint32_t length)
            {
                return Ask({.operation = FILESYSTEM_READ, .handle = handle, .offset = offset, .length = length});
            }

            //  'length' bytes of Data().

            Answer Write(uint64_t handle, uint64_t offset, uint32_t length)
            {
                return Ask({.operation = FILESYSTEM_WRITE, .handle = handle, .offset = offset, .length = length}, sizeof(FilesystemRequest), length);
            }

            //  One of the changes to a directory.

            Answer Change(uint32_t operation, minstd::string_view path, minstd::string_view new_name = {})
            {
                FilesystemRequest request = {.operation = operation, .volume = FILESYSTEM_BOOT_VOLUME, .new_name_length = static_cast<uint32_t>(new_name.length())};

                memcpy(request.path + path.length(), new_name.data(), new_name.length());

                return AskAbout(path, request);
            }

            Answer Close(uint64_t handle)
            {
                return Ask({.operation = FILESYSTEM_CLOSE, .handle = handle});
            }

            Answer Ask(const FilesystemRequest &request, size_t request_length = sizeof(FilesystemRequest), size_t data_length = 0)
            {
                Answer answer;
                task::ChannelCall call;

                call.request = &request;
                call.request_length = request_length;
                call.reply = &answer.reply_;
                call.reply_capacity = sizeof(answer.reply_);
                call.data_out = data_.data();
                call.data_out_length = data_length;
                call.data_in = data_.data();
                call.data_in_capacity = data_.size();

                answer.channel_ = GetChannel(ChannelId::FILESYSTEM).Call(call, CALL_TIMEOUT);
                answer.data_length_ = call.data_in_length;

                return answer;
            }

        private:
            data_type &data_;

            Answer AskAbout(minstd::string_view path, FilesystemRequest request)
            {
                request.path_length = static_cast<uint32_t>(path.length());
                memcpy(request.path, path.data(), minstd::min(path.length(), sizeof(request.path)));

                return Ask(request);
            }
        };

        //  All of 'path' read from its start, then the same pieces from its end, each of which the service seeks to.

        uint32_t CheckFile(CLISessionContext &context, Client &client, minstd::string_view path)
        {
            line_buffer buffer;

            const Answer opened = client.Open(path);
            const uint64_t handle = opened.reply_.handle;
            const uint64_t size = opened.reply_.size;
            const uint64_t pieces = (size + FILESYSTEM_DATA_SIZE - 1) / FILESYSTEM_DATA_SIZE;

            minstd::heap_buffer<uint8_t> whole(__os_dynamic_heap_resource, size);

            if (!opened.Gave(FILESYSTEM_SUCCESS) || (size == 0) || (whole.data() == nullptr))
            {
                context << minstd::format(buffer, "  FAIL: {} did not open ({}, {}), or its {} bytes don't fit\n", path, opened.channel_, opened.reply_.result, size);
                return 1;
            }

            bool same = true;
            const auto start = PhysicalTimer::Now();

            for (uint64_t piece = 0; same && (piece < pieces); piece++)
            {
                const Answer read = client.Read(handle, piece * FILESYSTEM_DATA_SIZE, FILESYSTEM_DATA_SIZE);

                same = read.Gave(FILESYSTEM_SUCCESS) && (whole.append(client.Data().data(), read.data_length_) == read.data_length_);
            }

            const microseconds forwards = duration_cast<microseconds>(PhysicalTimer::Now() - start);

            same = same && (whole.size() == size);

            for (uint64_t piece = pieces; same && (piece > 0); piece--)
            {
                const uint64_t offset = (piece - 1) * FILESYSTEM_DATA_SIZE;
                const Answer read = client.Read(handle, offset, FILESYSTEM_DATA_SIZE);

                same = read.Gave(FILESYSTEM_SUCCESS) && (read.data_length_ == minstd::min<uint64_t>(FILESYSTEM_DATA_SIZE, size - offset)) &&
                       (memcmp(client.Data().data(), whole.data() + offset, read.data_length_) == 0);
            }

            const Answer past = client.Read(handle, size, FILESYSTEM_DATA_SIZE);
            const Answer closed = client.Close(handle);
            const Answer after = client.Read(handle, 0, 1);

            if (!same || !past.Gave(FILESYSTEM_SUCCESS) || (past.data_length_ != 0) || !closed.Gave(FILESYSTEM_SUCCESS) || !after.Gave(FILESYSTEM_BAD_HANDLE))
            {
                context << minstd::format(buffer, "  FAIL: {}, {} bytes, read differently from its end, or its end or close was wrong ({}, {}, {})\n", path, size,
                                          past.reply_.result, closed.reply_.result, after.reply_.result);
                return 1;
            }

            context << minstd::format(buffer, "  {}: {} bytes in {} us, and the same from its end\n", path, size, forwards.count());

            return 0;
        }

        //  A listing asked for an entry at a time is the one that comes in pages, and it has 'file' with its size.

        uint32_t CheckListing(CLISessionContext &context, Client &client, minstd::string_view path, minstd::string_view file, uint64_t size)
        {
            line_buffer buffer;

            uint64_t count = 0;
            bool same = true;
            bool found = false;

            for (;;)
            {
                const Answer page = client.List(path, count);
                const size_t entries = page.data_length_ / sizeof(FilesystemEntry);

                if (!page.Gave(FILESYSTEM_SUCCESS) || (entries == 0))
                {
                    same = same && page.Gave(FILESYSTEM_SUCCESS);
                    break;
                }

                const FilesystemEntry entry = *reinterpret_cast<const FilesystemEntry *>(client.Data().data());

                if ((entries > 1) && same)
                {
                    const FilesystemEntry second = *reinterpret_cast<const FilesystemEntry *>(client.Data().data() + sizeof(FilesystemEntry));

                    client.List(path, count + 1);
                    same = (memcmp(&second, client.Data().data(), sizeof(second)) == 0);
                }

                const minstd::string_view name(entry.name, strnlen(entry.name, sizeof(entry.name)));

                found = found || ((name == file) && (entry.size == size) && (entry.type == FILESYSTEM_ENTRY_FILE));
                count++;
            }

            if (!same || !found)
            {
                context << minstd::format(buffer, "  FAIL: the listing of {}, {} entries: consistent {}, has {} {}\n", path, count, same, file, found);
                return 1;
            }

            context << minstd::format(buffer, "  {}: {} entries, {} among them\n", path, count, file);

            return 0;
        }

        uint32_t CheckRefusals(CLISessionContext &context, Client &client)
        {
            line_buffer buffer;

            FilesystemRequest long_path = {.operation = FILESYSTEM_OPEN, .volume = FILESYSTEM_BOOT_VOLUME, .path_length = FILESYSTEM_PATH_MAX + 1};
            FilesystemRequest short_request = {.operation = FILESYSTEM_VOLUME};

            const struct
            {
                const char *what_;
                Answer answer_;
                int32_t expected_;
            } cases[] = {
                {"a missing file", client.Open("/no_such_file.bin"), FILESYSTEM_NOT_FOUND},
                {"a missing directory", client.Open("/no_such_directory/hello.bin"), FILESYSTEM_NOT_FOUND},
                {"a directory's own name", client.Open("/drivers/"), FILESYSTEM_BAD_PATH},
                {"a relative path", client.Open("hello.bin"), FILESYSTEM_BAD_PATH},
                {"an empty path", client.Open(""), FILESYSTEM_BAD_PATH},
                {"a missing volume", client.Open("/hello.bin", 0, 1000), FILESYSTEM_NO_SUCH_VOLUME},
                {"a listing of a missing directory", client.List("/no_such_directory", 0), FILESYSTEM_NOT_FOUND},
                {"a path over the limit", client.Ask(long_path), FILESYSTEM_BAD_REQUEST},
                {"a short request", client.Ask(short_request, sizeof(FilesystemRequest) - 1), FILESYSTEM_BAD_REQUEST},
                {"an unknown operation", client.Ask({.operation = 1000}), FILESYSTEM_BAD_REQUEST},
                {"a handle from nowhere", client.Read(1, 0, 1), FILESYSTEM_STALE_HANDLE},
            };

            uint32_t failures = 0;

            for (const auto &each : cases)
            {
                if (!each.answer_.Gave(each.expected_))
                {
                    context << minstd::format(buffer, "  FAIL: {}: {}, {}, not {}\n", each.what_, each.answer_.channel_, each.answer_.reply_.result, each.expected_);
                    failures++;
                }
            }

            if (failures == 0)
            {
                context << "  bad requests refused\n";
            }

            return failures;
        }

        //  As many files as one client may have open, then one more.

        uint32_t CheckFileLimit(CLISessionContext &context, Client &client)
        {
            constexpr uint32_t MOST = 256;

            line_buffer buffer;
            auto handles = dynamic_new<minstd::array<uint64_t, MOST>>();
            uint32_t opened = 0;
            Answer last = client.Open("/hello.bin");

            while (last.Gave(FILESYSTEM_SUCCESS) && (opened < MOST))
            {
                (*handles)[opened++] = last.reply_.handle;
                last = client.Open("/hello.bin");
            }

            uint32_t closed = 0;

            for (uint32_t i = 0; i < opened; i++)
            {
                closed += client.Close((*handles)[i]).Gave(FILESYSTEM_SUCCESS) ? 1 : 0;
            }

            const Answer again = client.Open("/hello.bin");

            if (!last.Gave(FILESYSTEM_TOO_MANY_FILES) || (closed != opened) || !again.Gave(FILESYSTEM_SUCCESS) || !client.Close(again.reply_.handle).Gave(FILESYSTEM_SUCCESS))
            {
                context << minstd::format(buffer, "  FAIL: {} files opened, then {}; {} closed, then {}\n", opened, last.reply_.result, closed, again.reply_.result);
                return 1;
            }

            context << minstd::format(buffer, "  {} files open at once, and one more refused\n", opened);

            return 0;
        }

        template <typename Condition>
        bool Await(Condition condition)
        {
            for (milliseconds waited(0); !condition(); waited += POLL)
            {
                if (waited >= LIMIT)
                {
                    return false;
                }

                task::Task::GetTask().SleepFor(POLL);
            }

            return true;
        }

        //  The service killed with a file open: the handle is stale in its successor, and the file opens again.

        uint32_t CheckRestart(CLISessionContext &context, Client &client)
        {
            line_buffer buffer;

            const Answer before = client.Open("/hello.bin");
            const uint32_t starts = GetDriverStatus(DriverId::FILESYSTEM).starts;

            RestartDriver(DriverId::FILESYSTEM);

            const bool restarted = Await([starts]() { return GetDriverStatus(DriverId::FILESYSTEM).starts != starts; });
            const Answer stale = client.Read(before.reply_.handle, 0, 1);
            const Answer again = client.Open("/hello.bin");
            const Answer read = client.Read(again.reply_.handle, 0, 1);

            client.Close(again.reply_.handle);

            if (!restarted || !before.Gave(FILESYSTEM_SUCCESS) || !stale.Gave(FILESYSTEM_STALE_HANDLE) || !again.Gave(FILESYSTEM_SUCCESS) || !read.Gave(FILESYSTEM_SUCCESS))
            {
                context << minstd::format(buffer, "  FAIL: a restart: {}, an old handle gave {}, {}, opening again {}, reading {}\n", restarted, stale.channel_,
                                          stale.reply_.result, again.reply_.result, read.reply_.result);
                return 1;
            }

            context << "  after a restart an open file's handle is stale, and the file opens again\n";

            return 0;
        }

        //  The writing test's own directory, and what its file holds.

        constexpr minstd::string_view TEST_DIRECTORY("/filesystem test");
        constexpr minstd::string_view RENAMED_DIRECTORY("/filesystem test 2");
        constexpr minstd::string_view TEST_FILE("/filesystem test/written by the test.bin");
        constexpr minstd::string_view MOVED_FILE("/filesystem test 2/written by the test.bin");
        constexpr minstd::string_view RENAMED_FILE("/filesystem test/renamed.bin");

        constexpr uint32_t TEST_FILE_SIZE = 200000;

        constexpr uint8_t PatternAt(uint64_t offset, uint8_t generation)
        {
            return static_cast<uint8_t>((offset * 31) + ((offset >> 8) * 7) + generation);
        }

        Answer WritePattern(Client &client, uint64_t handle, uint64_t offset, uint32_t length, uint8_t generation)
        {
            for (uint32_t i = 0; i < length; i++)
            {
                client.Data()[i] = PatternAt(offset + i, generation);
            }

            return client.Write(handle, offset, length);
        }

        //  The file is all of generation 0 but for generation 1 from 'changed' to 'changed_end'.

        bool HoldsPattern(Client &client, uint64_t handle, uint64_t changed, uint64_t changed_end)
        {
            for (uint64_t offset = 0; offset < TEST_FILE_SIZE;)
            {
                const Answer read = client.Read(handle, offset, FILESYSTEM_DATA_SIZE);

                if (!read.Gave(FILESYSTEM_SUCCESS) || (read.data_length_ == 0) || (read.reply_.size != TEST_FILE_SIZE))
                {
                    return false;
                }

                for (size_t i = 0; i < read.data_length_; i++, offset++)
                {
                    if (client.Data()[i] != PatternAt(offset, ((offset >= changed) && (offset < changed_end)) ? 1 : 0))
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        void RemoveTestFiles(Client &client)
        {
            client.Change(FILESYSTEM_DELETE_FILE, TEST_FILE);
            client.Change(FILESYSTEM_DELETE_FILE, RENAMED_FILE);
            client.Change(FILESYSTEM_DELETE_FILE, MOVED_FILE);
            client.Change(FILESYSTEM_DELETE_DIRECTORY, TEST_DIRECTORY);
            client.Change(FILESYSTEM_DELETE_DIRECTORY, RENAMED_DIRECTORY);
        }

        bool SwapService()
        {
            const DriverStatus old = GetDriverStatus(DriverId::FILESYSTEM);

            const bool ended = SwapDriver(DriverId::FILESYSTEM) &&
                               Await([&old]()
                                     {
                                         const DriverStatus now = GetDriverStatus(DriverId::FILESYSTEM);
                                         return now.swaps + now.failed_swaps != old.swaps + old.failed_swaps;
                                     });

            return ended && (GetDriverStatus(DriverId::FILESYSTEM).swaps == old.swaps + 1);
        }

        //  Reads one open file over and over from its own task: every read must give what the first did.

        class ReadStream : public Runnable
        {
        public:
            explicit ReadStream(uint64_t handle)
                : client_(data_),
                  handle_(handle)
            {
            }

            void Run() override
            {
                const Answer first = client_.Read(handle_, 0, LENGTH);

                memcpy(expected_.data(), data_.data(), LENGTH);
                failures_ += (first.Gave(FILESYSTEM_SUCCESS) && (first.data_length_ == LENGTH)) ? 0 : 1;

                while (!stop_.load(minstd::memory_order_acquire))
                {
                    const Answer read = client_.Read(handle_, 0, LENGTH);

                    reads_++;
                    failures_ += (read.Gave(FILESYSTEM_SUCCESS) && (memcmp(expected_.data(), data_.data(), LENGTH) == 0)) ? 0 : 1;
                }
            }

            void Stop()
            {
                stop_.store(true, minstd::memory_order_release);
            }

            //  Once its task has ended.

            uint32_t Reads() const
            {
                return reads_;
            }

            uint32_t Failures() const
            {
                return failures_;
            }

        private:
            static constexpr uint32_t LENGTH = 4096;

            Client::data_type data_;
            minstd::array<uint8_t, LENGTH> expected_;
            Client client_;
            const uint64_t handle_;
            uint32_t reads_ = 0;
            uint32_t failures_ = 0;
            minstd::atomic<bool> stop_{false};
        };

        //  The service swapped twice with as many files open as a client may have, but for the one the swap itself opens.  Each stays open
        //      as it was: one half written, in a directory renamed since, and one that another task is reading.

        uint32_t CheckSwap(CLISessionContext &context, Client &client)
        {
            constexpr uint32_t MOST = 256;
            constexpr uint32_t HALF = TEST_FILE_SIZE / 2;
            constexpr uint32_t PIECE = 50000;

            line_buffer buffer;
            uint32_t failures = 0;

            auto check = [&](const char *what, bool held)
            {
                if (!held)
                {
                    context << minstd::format(buffer, "  FAIL: {}\n", what);
                    failures++;
                }
            };

            RemoveTestFiles(client);

            check("creating a directory", client.Change(FILESYSTEM_CREATE_DIRECTORY, TEST_DIRECTORY).Gave(FILESYSTEM_SUCCESS));

            const Answer writer = client.Open(TEST_FILE, FILESYSTEM_OPEN_WRITE | FILESYSTEM_OPEN_CREATE);
            const uint64_t written = writer.reply_.handle;

            check("creating a file", writer.Gave(FILESYSTEM_SUCCESS));

            for (uint32_t offset = 0; offset < HALF; offset += PIECE)
            {
                check("a write before the swap", WritePattern(client, written, offset, PIECE, 0).Gave(FILESYSTEM_SUCCESS));
            }

            check("renaming the directory of an open file",
                  client.Change(FILESYSTEM_RENAME_DIRECTORY, TEST_DIRECTORY, RENAMED_DIRECTORY.substr(1)).Gave(FILESYSTEM_SUCCESS));

            const Answer streamed = client.Open("/hello.bin");
            auto stream = dynamic_new<ReadStream>(streamed.reply_.handle);
            auto handles = dynamic_new<minstd::array<uint64_t, MOST>>();

            using ForkResult = ValueResult<task::TaskResultCodes, UUID>;

            const bool ready = stream && handles && streamed.Gave(FILESYSTEM_SUCCESS);
            const ForkResult reader = ready ? task::GetTaskManager().ForkKernelTask(stream.get(), "read stream") : ForkResult::Failure(task::TaskResultCodes::FAILURE);

            if (reader.Failed())
            {
                context << "  FAIL: no memory, file or task for the swap's reader\n";
                client.Close(streamed.reply_.handle);
                client.Close(written);
                RemoveTestFiles(client);
                return failures + 1;
            }

            uint32_t opened = 0;

            for (Answer next = client.Open("/drivers/sd_card.drv"); next.Gave(FILESYSTEM_SUCCESS) && (opened < MOST); next = client.Open("/drivers/sd_card.drv"))
            {
                (*handles)[opened++] = next.reply_.handle;
            }

            check("too few files opened", opened > 2);

            const uint64_t closed = (*handles)[--opened];

            client.Close(closed);

            const auto start = PhysicalTimer::Now();
            const bool swapped = SwapService();
            const milliseconds took = duration_cast<milliseconds>(PhysicalTimer::Now() - start);

            check("the service was not swapped", swapped);
            check("a file closed before the swap is open", client.Read(closed, 0, 1).Gave(FILESYSTEM_BAD_HANDLE));
            check("a file being written opened again after the swap", client.Open(MOVED_FILE).Gave(FILESYSTEM_BUSY));
            check("a write after the swap", WritePattern(client, written, HALF, PIECE, 0).Gave(FILESYSTEM_SUCCESS));
            check("the service was not swapped again", SwapService());
            check("a write after two swaps", WritePattern(client, written, HALF + PIECE, PIECE, 0).Gave(FILESYSTEM_SUCCESS));
            check("the file written across two swaps differs", HoldsPattern(client, written, 0, 0));

            const Answer reused = client.Open("/hello.bin");

            check("a file opened after a swap has an old file's handle", reused.Gave(FILESYSTEM_SUCCESS) && (reused.reply_.handle != closed));
            check("closing it", client.Close(reused.reply_.handle).Gave(FILESYSTEM_SUCCESS));

            uint32_t kept = 0;

            for (uint32_t i = 0; i < opened; i++)
            {
                const Answer read = client.Read((*handles)[i], 0, 1);

                kept += (read.Gave(FILESYSTEM_SUCCESS) && (read.data_length_ == 1) && client.Close((*handles)[i]).Gave(FILESYSTEM_SUCCESS)) ? 1 : 0;
            }

            if (kept != opened)
            {
                context << minstd::format(buffer, "  FAIL: {} of {} files stayed open\n", kept, opened);
                failures++;
            }

            stream->Stop();

            if (auto task = task::GetTaskManager().FindTask(*reader))
            {
                task->Join();
            }

            if (stream->Failures() != 0)
            {
                context << minstd::format(buffer, "  FAIL: {} of {} reads during the swaps failed or differed\n", stream->Failures(), stream->Reads());
                failures++;
            }

            check("closing the file that was read", client.Close(streamed.reply_.handle).Gave(FILESYSTEM_SUCCESS));
            check("closing the file that was written", client.Close(written).Gave(FILESYSTEM_SUCCESS));
            check("deleting the file", client.Change(FILESYSTEM_DELETE_FILE, MOVED_FILE).Gave(FILESYSTEM_SUCCESS));

            RemoveTestFiles(client);

            if (failures == 0)
            {
                context << minstd::format(buffer, "  the service swapped twice, the first in {} ms: {} files stayed open, and no read failed\n", took.count(), opened + 2);
            }

            return failures;
        }

        //  A directory and a file made, written, renamed and deleted.  The SD card's driver is killed under a write, and the service
        //      once the file is written.

        uint32_t CheckWriting(CLISessionContext &context, Client &client)
        {
            constexpr uint64_t CHANGED = 65000;
            constexpr uint64_t CHANGED_END = CHANGED + 1500;

            line_buffer buffer;
            uint32_t failures = 0;

            auto expect = [&](const char *what, const Answer &answer, int32_t expected = FILESYSTEM_SUCCESS)
            {
                if (!answer.Gave(expected))
                {
                    context << minstd::format(buffer, "  FAIL: {}: {}, {}, not {}\n", what, answer.channel_, answer.reply_.result, expected);
                    failures++;
                }
            };

            auto check = [&](const char *what, bool held)
            {
                if (!held)
                {
                    context << minstd::format(buffer, "  FAIL: {}\n", what);
                    failures++;
                }
            };

            RemoveTestFiles(client);

            expect("creating a directory", client.Change(FILESYSTEM_CREATE_DIRECTORY, TEST_DIRECTORY));
            expect("creating it again", client.Change(FILESYSTEM_CREATE_DIRECTORY, TEST_DIRECTORY), FILESYSTEM_ALREADY_EXISTS);
            expect("writing a missing file", client.Open(TEST_FILE, FILESYSTEM_OPEN_WRITE), FILESYSTEM_NOT_FOUND);

            const Answer created = client.Open(TEST_FILE, FILESYSTEM_OPEN_WRITE | FILESYSTEM_OPEN_CREATE);
            const uint64_t handle = created.reply_.handle;

            expect("creating a file", created);
            expect("opening a file being written", client.Open(TEST_FILE), FILESYSTEM_BUSY);
            expect("deleting an open file", client.Change(FILESYSTEM_DELETE_FILE, TEST_FILE), FILESYSTEM_BUSY);
            expect("renaming an open file", client.Change(FILESYSTEM_RENAME_FILE, TEST_FILE, "renamed.bin"), FILESYSTEM_BUSY);
            expect("writing past the end", client.Write(handle, 1, 1), FILESYSTEM_BAD_REQUEST);

            //  Pieces that don't line up with the volume's clusters.

            constexpr uint32_t PIECE = 50001;

            const DriverStatus sd_card = GetDriverStatus(DriverId::SD_CARD);
            const auto start = PhysicalTimer::Now();

            for (uint64_t offset = 0; offset < TEST_FILE_SIZE; offset += PIECE)
            {
                expect("a write", WritePattern(client, handle, offset, static_cast<uint32_t>(minstd::min<uint64_t>(PIECE, TEST_FILE_SIZE - offset)), 0));
            }

            const microseconds took = duration_cast<microseconds>(PhysicalTimer::Now() - start);

            RestartDriver(DriverId::SD_CARD);
            expect("a write over the middle, the SD card's driver killed", WritePattern(client, handle, CHANGED, CHANGED_END - CHANGED, 1));
            check("the SD card's driver did not restart", Await([&sd_card]() { return GetDriverStatus(DriverId::SD_CARD).starts > sd_card.starts; }));
            check("the file read by its writer differs", HoldsPattern(client, handle, CHANGED, CHANGED_END));

            const uint32_t starts = GetDriverStatus(DriverId::FILESYSTEM).starts;

            RestartDriver(DriverId::FILESYSTEM);
            check("the service did not restart", Await([starts]() { return GetDriverStatus(DriverId::FILESYSTEM).starts != starts; }));
            expect("a write with an old handle", client.Write(handle, 0, 1), FILESYSTEM_STALE_HANDLE);

            const Answer reader = client.Open(TEST_FILE);

            expect("opening it to read", reader);
            check("the file differs after a restart", HoldsPattern(client, reader.reply_.handle, CHANGED, CHANGED_END));
            expect("writing a file open to read", client.Write(reader.reply_.handle, 0, 1), FILESYSTEM_READ_ONLY);
            expect("closing it", client.Close(reader.reply_.handle));

            expect("renaming to no name", client.Change(FILESYSTEM_RENAME_FILE, TEST_FILE, ""), FILESYSTEM_BAD_PATH);
            expect("renaming the file", client.Change(FILESYSTEM_RENAME_FILE, TEST_FILE, "renamed.bin"));
            expect("opening its old name", client.Open(TEST_FILE), FILESYSTEM_NOT_FOUND);
            failures += CheckListing(context, client, TEST_DIRECTORY, "renamed.bin", TEST_FILE_SIZE);

            expect("deleting a directory with a file", client.Change(FILESYSTEM_DELETE_DIRECTORY, TEST_DIRECTORY), FILESYSTEM_NOT_EMPTY);
            expect("deleting the file", client.Change(FILESYSTEM_DELETE_FILE, RENAMED_FILE));
            expect("deleting it again", client.Change(FILESYSTEM_DELETE_FILE, RENAMED_FILE), FILESYSTEM_NOT_FOUND);
            expect("renaming the directory", client.Change(FILESYSTEM_RENAME_DIRECTORY, TEST_DIRECTORY, RENAMED_DIRECTORY.substr(1)));
            expect("listing its old name", client.List(TEST_DIRECTORY, 0), FILESYSTEM_NOT_FOUND);
            expect("deleting the directory", client.Change(FILESYSTEM_DELETE_DIRECTORY, RENAMED_DIRECTORY));
            expect("listing it", client.List(RENAMED_DIRECTORY, 0), FILESYSTEM_NOT_FOUND);

            RemoveTestFiles(client);

            if (failures == 0)
            {
                context << minstd::format(buffer, "  {} bytes written in {} us, and intact after the SD card's driver and the service were killed\n", TEST_FILE_SIZE,
                                          took.count());
            }

            return failures;
        }

        //  What the kernel reads files with doesn't notice the service being restarted between two reads.

        uint32_t CheckBootFile(CLISessionContext &context, Client::data_type &data)
        {
            line_buffer buffer;

            minstd::heap_buffer<uint8_t> whole(__os_dynamic_heap_resource, FILESYSTEM_DATA_SIZE);
            const minstd::byte_region expected(whole.data(), whole.buffer_size());
            const minstd::byte_region pieces(data);

            auto file = BootFile::Open(minstd::string_view("hello.bin"));
            const auto missing = BootFile::Open(minstd::string_view("/no_such_file.bin"));

            if (!file || missing || (missing.error() != BootFileResultCode::NOT_FOUND) || (file->Size() > expected.length()))
            {
                context << "  FAIL: a boot file did not open, or a missing one did\n";
                return 1;
            }

            const size_t half = file->Size() / 2;
            const auto all = file->Read(0, expected);
            const auto first = file->Read(0, pieces.subregion(0, half));
            const uint32_t starts = GetDriverStatus(DriverId::FILESYSTEM).starts;

            RestartDriver(DriverId::FILESYSTEM);

            const bool restarted = Await([starts]() { return GetDriverStatus(DriverId::FILESYSTEM).starts != starts; });
            const auto rest = file->Read(half, pieces.subregion(half));

            if (!restarted || !all || !first || !rest || (*all != file->Size()) || (*first + *rest != *all) ||
                !minstd::equal_bytes(expected.view().first(*all), pieces.view().first(*all)))
            {
                context << "  FAIL: a boot file read across a restart differs\n";
                return 1;
            }

            context << minstd::format(buffer, "  a kernel reader's {} bytes are the same across a restart\n", *all);

            return 0;
        }
    } // namespace filesystem_test

    void CLITestFilesystemCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        using namespace filesystem_test;

        line_buffer buffer;

        context << "\ntest filesystem: the EL0 filesystem service\n";

        auto data = dynamic_new<Client::data_type>();

        if (!data)
        {
            context << "FAIL: filesystem test -- no memory\n";
            return;
        }

        Client client(*data);
        uint32_t failures = 0;

        const Answer volume = client.Volume(FILESYSTEM_BOOT_VOLUME);

        if (!volume.Gave(FILESYSTEM_SUCCESS))
        {
            context << minstd::format(buffer, "  FAIL: the service did not answer ({}, {})\n", volume.channel_, volume.reply_.result);
            failures++;
        }
        else
        {
            context << minstd::format(buffer, "  volume 0 is '{}'\n", minstd::string_view(reinterpret_cast<const char *>(client.Data().data()), volume.data_length_));

            const Answer hello = client.Open("/hello.bin");

            client.Close(hello.reply_.handle);

            failures += CheckRestart(context, client) + CheckFile(context, client, "/hello.bin") + CheckFile(context, client, "/drivers/sd_card.drv") +
                        CheckFile(context, client, "/kernel8.img") + CheckListing(context, client, "/", "HELLO.BIN", hello.reply_.size) +
                        CheckRefusals(context, client) + CheckFileLimit(context, client) + CheckWriting(context, client) + CheckSwap(context, client) +
                        CheckBootFile(context, *data);
        }

        if (failures == 0)
        {
            context << "PASS: filesystem test\n";
        }
        else
        {
            context << minstd::format(buffer, "FAIL: filesystem test -- {} check(s) failed\n", failures);
        }
    }
} // namespace cli::commands
