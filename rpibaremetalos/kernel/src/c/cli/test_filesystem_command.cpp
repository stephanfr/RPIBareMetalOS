// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <array>
#include <chrono>
#include <fixed_string>
#include <format>
#include <string_view>

#include "devices/physical_timer.h"
#include "filesystem/boot_file.h"
#include "filesystem/filesystems.h"
#include "heaps.h"
#include "services/driver_manager.h"
#include "task/channels.h"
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

            const data_type &Data() const
            {
                return data_;
            }

            Answer Volume(uint32_t volume)
            {
                return Ask({.operation = FILESYSTEM_VOLUME, .volume = volume});
            }

            Answer Open(minstd::string_view path, uint32_t volume = FILESYSTEM_BOOT_VOLUME)
            {
                return AskAbout(path, {.operation = FILESYSTEM_OPEN, .volume = volume});
            }

            Answer List(minstd::string_view path, uint64_t first)
            {
                return AskAbout(path, {.operation = FILESYSTEM_LIST, .volume = FILESYSTEM_BOOT_VOLUME, .offset = first});
            }

            Answer Read(uint64_t handle, uint64_t offset, uint32_t length)
            {
                return Ask({.operation = FILESYSTEM_READ, .handle = handle, .offset = offset, .length = length});
            }

            Answer Close(uint64_t handle)
            {
                return Ask({.operation = FILESYSTEM_CLOSE, .handle = handle});
            }

            Answer Ask(const FilesystemRequest &request, size_t request_length = sizeof(FilesystemRequest))
            {
                Answer answer;
                task::ChannelCall call;

                call.request = &request;
                call.request_length = request_length;
                call.reply = &answer.reply_;
                call.reply_capacity = sizeof(answer.reply_);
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

        //  Reads all of 'path' both ways, 64 KB at a time, and compares the bytes.

        uint32_t CheckFile(CLISessionContext &context, Client &client, const char *path)
        {
            line_buffer buffer;

            auto own = filesystems::OpenOnBootPartition(path);
            const Answer opened = client.Open(minstd::string_view(path));

            if (own.Failed() || !opened.Gave(FILESYSTEM_SUCCESS) || (opened.reply_.size != *own->Size()))
            {
                context << minstd::format(buffer, "  FAIL: {} did not open, or differs in size ({}, {})\n", path, opened.channel_, opened.reply_.result);
                return 1;
            }

            const uint64_t size = opened.reply_.size;
            uint64_t offset = 0;
            bool same = true;
            microseconds own_time(0);
            microseconds service_time(0);

            minstd::heap_buffer<uint8_t> expected(__os_dynamic_heap_resource, FILESYSTEM_DATA_SIZE);

            while (same && (offset < size))
            {
                const auto start = PhysicalTimer::Now();

                expected.clear();
                same = (own->Read(expected) == filesystems::FilesystemResultCodes::SUCCESS);

                const auto middle = PhysicalTimer::Now();
                const Answer read = client.Read(opened.reply_.handle, offset, FILESYSTEM_DATA_SIZE);

                service_time += duration_cast<microseconds>(PhysicalTimer::Now() - middle);
                own_time += duration_cast<microseconds>(middle - start);

                same = same && read.Gave(FILESYSTEM_SUCCESS) && (read.data_length_ == expected.size()) && (read.data_length_ > 0) &&
                       (memcmp(client.Data().data(), expected.data(), read.data_length_) == 0);
                offset += read.data_length_;
            }

            //  Again from the middle, which the service has to seek to, and past the end.

            const uint64_t middle = size / 2;
            uint8_t at_middle[16] = {};
            minstd::heap_buffer<uint8_t> tail(__os_dynamic_heap_resource, sizeof(at_middle));

            same = same && (own->Seek(static_cast<uint32_t>(middle)) == filesystems::FilesystemResultCodes::SUCCESS) &&
                   (own->Read(tail) == filesystems::FilesystemResultCodes::SUCCESS);

            const Answer sought = client.Read(opened.reply_.handle, middle, sizeof(at_middle));

            same = same && sought.Gave(FILESYSTEM_SUCCESS) && (sought.data_length_ == tail.size()) &&
                   (memcmp(client.Data().data(), tail.data(), tail.size()) == 0);

            const Answer past = client.Read(opened.reply_.handle, size, FILESYSTEM_DATA_SIZE);
            const Answer closed = client.Close(opened.reply_.handle);
            const Answer after = client.Read(opened.reply_.handle, 0, 1);

            if (!same || !past.Gave(FILESYSTEM_SUCCESS) || (past.data_length_ != 0) || !closed.Gave(FILESYSTEM_SUCCESS) || !after.Gave(FILESYSTEM_BAD_HANDLE))
            {
                context << minstd::format(buffer, "  FAIL: {} differs by {} of {} bytes, or its end or close did ({}, {}, {})\n", path, offset, size,
                                          past.reply_.result, closed.reply_.result, after.reply_.result);
                return 1;
            }

            context << minstd::format(buffer, "  {}: {} bytes the same, in {} us from the kernel and {} us from the service\n", path, size,
                                      own_time.count(), service_time.count());

            return 0;
        }

        //  Every entry the kernel sees in the directory is in the service's listing, in the same order, and no other.

        uint32_t CheckListing(CLISessionContext &context, Client &client, const char *path)
        {
            line_buffer buffer;

            auto filesystem = filesystems::GetBootFilesystem();

            if (filesystem.Failed())
            {
                context << "  FAIL: no boot filesystem\n";
                return 1;
            }

            auto directory = filesystem->GetDirectory(minstd::fixed_string<MAX_FILENAME_LENGTH>(path));

            if (directory.Failed())
            {
                context << minstd::format(buffer, "  FAIL: the kernel has no {}\n", path);
                return 1;
            }

            Answer page = client.List(minstd::string_view(path), 0);
            uint64_t count = 0;
            uint64_t page_start = 0;
            bool same = true;

            auto compare = [&](const filesystems::FilesystemDirectoryEntry &entry)
            {
                if (count - page_start == page.data_length_ / sizeof(FilesystemEntry))
                {
                    page_start = count;
                    page = client.List(minstd::string_view(path), count);
                }

                const size_t offset = (count - page_start) * sizeof(FilesystemEntry);

                if (!page.Gave(FILESYSTEM_SUCCESS) || (offset + sizeof(FilesystemEntry) > page.data_length_))
                {
                    same = false;
                    return filesystems::FilesystemDirectoryVisitorCallbackStatus::FINISHED;
                }

                const FilesystemEntry &listed = *reinterpret_cast<const FilesystemEntry *>(client.Data().data() + offset);
                const minstd::string_view name(listed.name, strnlen(listed.name, sizeof(listed.name)));

                same = same && (name == minstd::string_view(entry.Name().c_str(), entry.Name().length())) && (listed.size == entry.Size()) &&
                       (listed.attributes == entry.Attributes()) && ((listed.type == FILESYSTEM_ENTRY_DIRECTORY) == entry.IsDirectory());
                count++;

                return filesystems::FilesystemDirectoryVisitorCallbackStatus::NEXT;
            };

            const bool visited = (directory->VisitDirectory(compare) == filesystems::FilesystemResultCodes::SUCCESS);
            const Answer end = client.List(minstd::string_view(path), count);

            if (!visited || !same || (count == 0) || !end.Gave(FILESYSTEM_SUCCESS) || (end.data_length_ != 0))
            {
                context << minstd::format(buffer, "  FAIL: the listing of {} differs after {} entries\n", path, count);
                return 1;
            }

            context << minstd::format(buffer, "  {}: {} entries the same\n", path, count);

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
                {"a missing volume", client.Open("/hello.bin", 1000), FILESYSTEM_NO_SUCH_VOLUME},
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

        //  The service replaced: no state is handed over yet, so its files go as they do in a restart.

        uint32_t CheckSwap(CLISessionContext &context, Client &client)
        {
            line_buffer buffer;

            const Answer before = client.Open("/hello.bin");
            const DriverStatus old = GetDriverStatus(DriverId::FILESYSTEM);
            const bool started = SwapDriver(DriverId::FILESYSTEM);

            const bool ended = started && Await([&old]()
                                                {
                                                    const DriverStatus now = GetDriverStatus(DriverId::FILESYSTEM);
                                                    return now.swaps + now.failed_swaps != old.swaps + old.failed_swaps;
                                                });

            const bool swapped = ended && (GetDriverStatus(DriverId::FILESYSTEM).swaps == old.swaps + 1);
            const Answer stale = client.Read(before.reply_.handle, 0, 1);
            const Answer again = client.Open("/hello.bin");

            if (!swapped || !before.Gave(FILESYSTEM_SUCCESS) || !stale.Gave(FILESYSTEM_STALE_HANDLE) || !again.Gave(FILESYSTEM_SUCCESS))
            {
                context << minstd::format(buffer, "  FAIL: a swap: {}, an old handle gave {}, {}, opening again {}\n", swapped, stale.channel_,
                                          stale.reply_.result, again.reply_.result);
                return 1;
            }

            context << "  the service swapped, and the file opens again\n";

            return 0;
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

        context << "\ntest filesystem: the EL0 filesystem service, against the kernel's own FAT32\n";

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

            //  The restart comes first: the service then sees what the CLI's commands have changed since the boot.

            failures += CheckRestart(context, client) + CheckFile(context, client, "/hello.bin") + CheckFile(context, client, "/drivers/sd_card.drv") +
                        CheckFile(context, client, "/kernel8.img") + CheckListing(context, client, "/") + CheckListing(context, client, "/drivers") +
                        CheckRefusals(context, client) + CheckFileLimit(context, client) + CheckSwap(context, client) + CheckBootFile(context, *data);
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
