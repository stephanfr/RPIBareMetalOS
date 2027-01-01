#include "task/user_binary_loader.h"

#include <string.h>

#include <bytes>

#include "os_entity.h"

#include "filesystem/boot_file.h"

#include "devices/log.h"
#include "heaps.h"
#include "platform/memory_model.h"
#include "services/boot_bundle.h"
#include "signing_keys.h"

namespace task
{
    namespace
    {
        constexpr uint64_t CACHE_LINE_SIZE = 64;

        constexpr uint64_t RoundUpToPage(uint64_t value)
        {
            return (value + BYTES_4K - 1) & ~(BYTES_4K - 1);
        }

        //  The I-cache is PIPT on A53/A72/A76, so cleaning and invalidating through ANY
        //      alias of the physical page works -- here, the kernel VA we copied through.
        //      Without this a board can execute stale I-cache contents on the first run;
        //      QEMU never shows it.

        void SynchronizeInstructionCache(uint64_t kernel_va, uint64_t length)
        {
            for (uint64_t address = kernel_va; address < kernel_va + length; address += CACHE_LINE_SIZE)
            {
                asm volatile("dc cvau, %0" ::"r"(address) : "memory");
                asm volatile("ic ivau, %0" ::"r"(address) : "memory");
            }

            asm volatile("dsb ish" ::: "memory");
            asm volatile("isb" ::: "memory");
        }

        //  The region hands back the kernel VA it was given.

        void ReleaseStatisticsPages(void *pages, uint64_t size)
        {
            MemoryModel::ReleaseUserFrame(MemoryPagePointer{KernelVirtualAddressToPhysical(reinterpret_cast<uint64_t>(pages))}, size);
        }

        //  Reads 'path' from the boot filesystem into file_block, RoundUpToPage(image_size) bytes the caller releases.

        TaskResultCodes ReadImageFile(const minstd::string &path, MemoryPagePointer &file_block, uint64_t &image_size)
        {
            auto file = BootFile::Open(minstd::string_view(path.c_str(), path.length()));

            if (!file)
            {
                LogError("LoadUserBinary: cannot open '%s': %s\n", path.c_str(), ToString(file.error()).data());

                return (file.error() == BootFileResultCode::NOT_FOUND) ? TaskResultCodes::USER_BINARY_NOT_FOUND : TaskResultCodes::USER_BINARY_UNREADABLE;
            }

            if (file->Size() < UserImageHeader::SIZE)
            {
                return TaskResultCodes::USER_BINARY_MALFORMED;
            }

            image_size = file->Size();

            //  Read the whole file into a kernel buffer, dereferenced through the kernel VA.

            file_block = MemoryModel::AllocateUserFrame(RoundUpToPage(image_size));

            if (file_block == 0)
            {
                return TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK;
            }

            const auto read = file->Read(0, minstd::byte_region((uint8_t *)file_block, image_size));

            if (!read || (*read != image_size))
            {
                MemoryModel::ReleaseUserFrame(file_block, RoundUpToPage(image_size));
                return TaskResultCodes::USER_BINARY_UNREADABLE;
            }

            return TaskResultCodes::SUCCESS;
        }

        //  Validates the image in [image, image + image_size), a kernel buffer the caller keeps, and maps a copy of it.
        //      statistics is null for an ordinary process.

        ValueResult<TaskResultCodes, uint64_t> MapImage(const minstd::string &path,
                                                        const uint8_t *image,
                                                        uint64_t image_size,
                                                        AddressSpace &address_space,
                                                        uint32_t process_id,
                                                        system_stats::UserStatisticsRegion **statistics)
        {
            using Result = ValueResult<TaskResultCodes, uint64_t>;

            const UserSpaceLayout &layout = MemoryModel::UserSpace();

            if (image_size < UserImageHeader::SIZE)
            {
                return Result::Failure(TaskResultCodes::USER_BINARY_MALFORMED);
            }

            //  Validate before mapping anything.

            const UserImageHeader *header = (const UserImageHeader *)image;

            const uint64_t text_size = header->text_size_;
            const uint64_t stats_size = header->stats_size_;
            const uint64_t data_size = header->data_size_;
            const uint64_t bss_size = header->bss_size_;
            const uint64_t data_span = RoundUpToPage(data_size + bss_size);
            const uint64_t image_span = layout.start_base - layout.image_base;

            //  Each size is bounded on its own before any sum, so the sums cannot wrap.

            const bool valid = (header->magic_ == UserImageHeader::MAGIC) &&
                               ((text_size & (BYTES_4K - 1)) == 0) &&
                               ((stats_size & (BYTES_4K - 1)) == 0) &&
                               (text_size >= UserImageHeader::SIZE) &&
                               (text_size <= image_span) &&
                               (stats_size <= image_span) &&
                               (data_size <= image_span) &&
                               (bss_size <= image_span) &&
                               (text_size + stats_size + data_size == image_size) &&
                               (text_size + stats_size + data_span <= image_span);

            if (!valid)
            {
                LogError("LoadUserBinary: '%s' is not a valid user image\n", path.c_str());
                return Result::Failure(TaskResultCodes::USER_BINARY_MALFORMED);
            }

            //  Text: header + code + rodata, mapped read-only and EL0-executable.

            MemoryPagePointer text_block = MemoryModel::AllocateUserFrame(text_size);

            if (text_block == 0)
            {
                return Result::Failure(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
            }

            memcpy((uint8_t *)text_block, image, text_size);
            SynchronizeInstructionCache((uint64_t)(uint8_t *)text_block, text_size);

            if (!address_space.MapPages(layout.image_base, text_block.Physical(), text_size,
                                        Stage2AccessPermission::EL1_READ_ONLY_EL0_READ_ONLY, true))
            {
                MemoryModel::ReleaseUserFrame(text_block, text_size);
                return Result::Failure(TaskResultCodes::UNABLE_TO_MAP_USER_BINARY);
            }

            //  Statistics.  An ordinary process's are private data: mapped RW like any other, owned by
            //      the address space, and never registered.

            if ((stats_size > 0) && (statistics == nullptr))
            {
                MemoryPagePointer stats_block = MemoryModel::AllocateUserFrame(stats_size);

                if (stats_block == 0)
                {
                    return Result::Failure(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
                }

                memcpy((uint8_t *)stats_block, image + text_size, stats_size);

                if (!address_space.MapPages(layout.image_base + text_size, stats_block.Physical(), stats_size,
                                            Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false))
                {
                    MemoryModel::ReleaseUserFrame(stats_block, stats_size);
                    return Result::Failure(TaskResultCodes::UNABLE_TO_MAP_USER_BINARY);
                }
            }
            else if (stats_size > 0)
            {
                //  A service's are copied into pages the KERNEL owns and validated there, out of the
                //      process's reach, then mapped RW into the process and registered.  The kernel keeps
                //      reading the pages after the address space is gone, until no reader can reach them.

                MemoryPagePointer stats_block = MemoryModel::AllocateUserFrame(stats_size);

                if (stats_block == 0)
                {
                    return Result::Failure(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
                }

                memcpy((uint8_t *)stats_block, image + text_size, stats_size);

                const auto validation = system_stats::UserStatisticsRegion::Validate((uint8_t *)stats_block, stats_size);

                if (validation.Failed())
                {
                    LogError("LoadUserBinary: '%s' has a malformed statistics section\n", path.c_str());
                    MemoryModel::ReleaseUserFrame(stats_block, stats_size);
                    return Result::Failure(TaskResultCodes::USER_BINARY_MALFORMED);
                }

                //  More than the database could ever hold: refuse before allocating a kernel object for each.

                const uint32_t statistic_count = validation.Value();

                if (statistic_count > system_stats::GetSystemStatisticsDB().Capacity())
                {
                    LogError("LoadUserBinary: '%s' defines %u statistics, more than the %u the system can hold\n",
                             path.c_str(), statistic_count, system_stats::GetSystemStatisticsDB().Capacity());
                    MemoryModel::ReleaseUserFrame(stats_block, stats_size);
                    return Result::Failure(TaskResultCodes::USER_BINARY_MALFORMED);
                }

                const auto region = system_stats::UserStatisticsRegion::Create((uint8_t *)stats_block, stats_size, process_id, ReleaseStatisticsPages, __os_dynamic_heap_resource);

                if (region.Failed())
                {
                    MemoryModel::ReleaseUserFrame(stats_block, stats_size);
                    return Result::Failure(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
                }

                *statistics = region.Value();

                //  From here the region owns stats_block, and the caller retires the region.

                if (!address_space.MapPages(layout.image_base + text_size, stats_block.Physical(), stats_size,
                                            Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false))
                {
                    return Result::Failure(TaskResultCodes::UNABLE_TO_MAP_USER_BINARY);
                }

                //  A full database is not fatal: the process runs, and its statistics are not visible outside it.

                const system_stats::SystemStatisticsDB::StatsDBResultCodes registration_result = (*statistics)->Register(system_stats::GetSystemStatisticsDB());

                if (registration_result != system_stats::SystemStatisticsDB::StatsDBResultCodes::SUCCESS)
                {
                    LogWarning("LoadUserBinary: registered %u of %u statistics of '%s': result %u\n",
                               (*statistics)->Registered(), (*statistics)->Count(), path.c_str(), static_cast<uint32_t>(registration_result));
                }
            }

            //  Data + bss: one block, zeroed, with the initialised bytes copied over the front.

            if (data_span > 0)
            {
                MemoryPagePointer data_block = MemoryModel::AllocateUserFrame(data_span);

                if (data_block == 0)
                {
                    return Result::Failure(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
                }

                uint8_t *data = (uint8_t *)data_block;

                memset(data, 0, data_span);

                if (data_size > 0)
                {
                    memcpy(data, image + text_size + stats_size, data_size);
                }

                if (!address_space.MapPages(layout.image_base + text_size + stats_size, data_block.Physical(), data_span,
                                            Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false))
                {
                    MemoryModel::ReleaseUserFrame(data_block, data_span);
                    return Result::Failure(TaskResultCodes::UNABLE_TO_MAP_USER_BINARY);
                }
            }


            return Result::Success(layout.image_base + UserImageHeader::SIZE);
        }

        //  Runs map(byte_view) on the bytes of 'path', which are gone when this returns.

        template <typename Result, typename Map>
        Result WithImage(const minstd::string &path, Map map)
        {
            MemoryPagePointer file_block{0};
            uint64_t image_size = 0;

            const TaskResultCodes read = ReadImageFile(path, file_block, image_size);

            if (read != TaskResultCodes::SUCCESS)
            {
                return Result::Failure(read);
            }

            const Result mapped = map(minstd::byte_view((const uint8_t *)file_block, image_size));

            MemoryModel::ReleaseUserFrame(file_block, RoundUpToPage(image_size));

            return mapped;
        }

        using EntryResult = ValueResult<TaskResultCodes, uint64_t>;
    }

#ifdef WITH_TESTS
    ValueResult<TaskResultCodes, uint64_t> LoadUserBinary(const minstd::string &path, AddressSpace &address_space)
    {
        return WithImage<EntryResult>(path, [&](minstd::byte_view image)
                                      { return MapImage(path, image.data(), image.length(), address_space, system_stats::SystemStatistic::KERNEL_PROCESS_ID, nullptr); });
    }

    ValueResult<TaskResultCodes, uint64_t> LoadUserBinary(const minstd::string &path,
                                                          AddressSpace &address_space,
                                                          uint32_t process_id,
                                                          system_stats::UserStatisticsRegion *&statistics)
    {
        statistics = nullptr;

        return WithImage<EntryResult>(path, [&](minstd::byte_view image)
                                      { return MapImage(path, image.data(), image.length(), address_space, process_id, &statistics); });
    }
#else
    ValueResult<TaskResultCodes, uint64_t> LoadUserBinary(const minstd::string &path, AddressSpace &)
    {
        LogError("LoadUserBinary: '%s' refused: a release runs only signed programs\n", path.c_str());

        return ValueResult<TaskResultCodes, uint64_t>::Failure(TaskResultCodes::PROGRAM_REFUSED);
    }

    ValueResult<TaskResultCodes, uint64_t> LoadUserBinary(const minstd::string &path,
                                                          AddressSpace &address_space,
                                                          uint32_t,
                                                          system_stats::UserStatisticsRegion *&statistics)
    {
        statistics = nullptr;

        return LoadUserBinary(path, address_space);
    }
#endif

    ProgramFileReadResult ReadProgramFile(const minstd::string &path)
    {
        if (strncmp(path.c_str(), BOOT_BUNDLE_PREFIX, sizeof(BOOT_BUNDLE_PREFIX) - 1) == 0)
        {
            const auto in_bundle = FindInBootBundle(BootBundle(), minstd::string_view(path.c_str() + sizeof(BOOT_BUNDLE_PREFIX) - 1));

            if (!in_bundle.has_value())
            {
                LogError("LoadUserBinary: '%s' is not in the boot bundle\n", path.c_str());
                return minstd::unexpected(TaskResultCodes::USER_BINARY_NOT_FOUND);
            }

            KeptProgramFilePointer file = dynamic_new<KeptProgramFile>(*in_bundle);

            if (!file)
            {
                return minstd::unexpected(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
            }

            return minstd::move(file);
        }

        MemoryPagePointer file_block{0};
        uint64_t length = 0;

        const TaskResultCodes read = ReadImageFile(path, file_block, length);

        if (read != TaskResultCodes::SUCCESS)
        {
            return minstd::unexpected(read);
        }

        KeptProgramFilePointer file = dynamic_new<KeptProgramFile>(file_block, RoundUpToPage(length), length);

        if (!file)
        {
            MemoryModel::ReleaseUserFrame(file_block, RoundUpToPage(length));
            return minstd::unexpected(TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK);
        }

        return minstd::move(file);
    }

    ValueResult<TaskResultCodes, LoadedProgram> LoadProgram(const minstd::string &path,
                                                            minstd::byte_view bytes,
                                                            const ExpectedProgram &expected,
                                                            AddressSpace &address_space,
                                                            uint32_t process_id,
                                                            system_stats::UserStatisticsRegion *&statistics)
    {
        using Result = ValueResult<TaskResultCodes, LoadedProgram>;

        statistics = nullptr;

        const ProgramFileResult file = OpenProgramFile(bytes, expected, {.keys_ = SIGNING_KEYS, .count_ = SIGNING_KEY_COUNT});

        if (!file)
        {
            LogError("%s '%s' refused: '%s' is %s\n", ToString(expected.kind_).data(), expected.name_.data(), path.c_str(), ToString(file.error()).data());
            return Result::Failure(TaskResultCodes::PROGRAM_REFUSED);
        }

        const auto entry = MapImage(path, file->image_.data(), file->image_.length(), address_space, process_id, &statistics);

        if (entry.Failed())
        {
            return Result::Failure(entry.ResultCode());
        }

        return Result::Success(LoadedProgram{.entry_ = entry.Value(), .grants_ = file->grants_});
    }
} // namespace task