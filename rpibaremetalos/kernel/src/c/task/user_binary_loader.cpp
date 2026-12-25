#include "task/user_binary_loader.h"

#include <string.h>

#include <buffer>
#include <list>
#include <__memory_resource/monotonic_buffer_resource.h>
#include <__memory_resource/polymorphic_allocator.h>

#include "os_entity.h"

#include "filesystem/filesystems.h"

#include "devices/log.h"
#include "heaps.h"
#include "platform/memory_model.h"
#include "signing_keys.h"
#include "task/embedded_images.h"

namespace task
{
    namespace
    {
        constexpr uint32_t MAX_FILESYSTEMS_TO_SEARCH = 8;
        constexpr uint64_t CACHE_LINE_SIZE = 64;

        constexpr uint64_t RoundUpToPage(uint64_t value)
        {
            return (value + BYTES_4K - 1) & ~(BYTES_4K - 1);
        }

        //  minstd::buffer over memory we already own.  File::Read() takes a buffer<uint8_t>&,
        //      and the image goes into a page block from MemoryModel::AllocateUserFrame rather
        //      than the dynamic heap -- a user binary can be far larger than a heap
        //      allocation should be.

        class raw_buffer : public minstd::buffer<uint8_t>
        {
        public:
            raw_buffer(uint8_t *data, size_t capacity)
                : data_(data), capacity_(capacity), size_(0)
            {
            }

            size_t buffer_size() const override { return capacity_; }
            size_t size() const override { return size_; }
            size_t space_remaining() const override { return capacity_ - size_; }

            void clear() override { size_ = 0; }

            uint8_t &operator[](size_t index) override { return data_[index]; }
            const uint8_t &operator[](size_t index) const override { return data_[index]; }

            uint8_t *data() override { return data_; }
            const uint8_t *data() const override { return data_; }

            //  Both append() overloads return how many elements were appended, as
            //      minstd::buffer's contract says -- NOT the new size.  File::Read() adds the
            //      return value to its file offset, so returning the size made it believe it
            //      had read far more than it had and stop early, silently truncating every
            //      image after its first couple of KB.

            size_t append(uint8_t element) override
            {
                if (size_ < capacity_)
                {
                    data_[size_++] = element;
                    return 1;
                }

                return 0;
            }

            size_t append(const uint8_t *block, size_t count) override
            {
                if (count > capacity_ - size_)
                {
                    count = capacity_ - size_;
                }

                memcpy(data_ + size_, block, count);
                size_ += count;

                return count;
            }

            void pop_back() override
            {
                if (size_ > 0)
                {
                    size_--;
                }
            }

        private:
            uint8_t *data_;
            size_t capacity_;
            size_t size_;
        };

        //  The boot partition is where the build's mcopy puts the user binary, alongside
        //      kernel8.img and cmdline.txt.

        filesystems::Filesystem *FindBootFilesystem()
        {
            using uuid_node_type = minstd::list<UUID>::node_type;

            alignas(uuid_node_type) uint8_t list_buffer[sizeof(uuid_node_type) * MAX_FILESYSTEMS_TO_SEARCH +
                                                        alignof(uuid_node_type) * MAX_FILESYSTEMS_TO_SEARCH];
            minstd::pmr::monotonic_buffer_resource list_resource(list_buffer, sizeof(list_buffer), nullptr);
            minstd::pmr::polymorphic_allocator<uuid_node_type> list_allocator(&list_resource);
            minstd::list<UUID> filesystem_ids(list_allocator);

            GetOSEntityRegistry().FindEntitiesByType(OSEntityTypes::FILESYSTEM, filesystem_ids);

            for (const auto &filesystem_id : filesystem_ids)
            {
                auto entity = GetOSEntityRegistry().GetEntityById(filesystem_id);

                if (entity.Failed())
                {
                    continue;
                }

                auto &filesystem = static_cast<filesystems::Filesystem &>(entity);

                if (filesystem.IsBoot())
                {
                    return &filesystem;
                }
            }

            return nullptr;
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
            filesystems::Filesystem *filesystem = FindBootFilesystem();

            if (filesystem == nullptr)
            {
                LogError("LoadUserBinary: no boot filesystem is mounted\n");
                return TaskResultCodes::USER_BINARY_NOT_FOUND;
            }

            auto root_directory = filesystem->GetRootDirectory();

            if (root_directory.Failed())
            {
                return TaskResultCodes::USER_BINARY_NOT_FOUND;
            }

            auto file = root_directory->OpenFile(path, filesystems::FileModes::READ);

            if (file.Failed())
            {
                LogError("LoadUserBinary: cannot open '%s'\n", path.c_str());
                return TaskResultCodes::USER_BINARY_NOT_FOUND;
            }

            auto file_size = file->Size();

            if (file_size.Failed() || (file_size.Value() < UserImageHeader::SIZE))
            {
                return TaskResultCodes::USER_BINARY_MALFORMED;
            }

            image_size = file_size.Value();

            //  Read the whole file into a kernel buffer, dereferenced through the kernel VA.

            file_block = MemoryModel::AllocateUserFrame(RoundUpToPage(image_size));

            if (file_block == 0)
            {
                return TaskResultCodes::UNABLE_TO_ALLOCATE_MEMORY_FOR_NEW_TASK;
            }

            raw_buffer image_buffer((uint8_t *)file_block, RoundUpToPage(image_size));

            if (file->Read(image_buffer) != filesystems::FilesystemResultCodes::SUCCESS)
            {
                MemoryModel::ReleaseUserFrame(file_block, RoundUpToPage(image_size));
                return TaskResultCodes::USER_BINARY_UNREADABLE;
            }

            file->Close();

            //  Read() reports success for a short read too, so check that every byte arrived: a
            //      truncated image would otherwise run with its tail silently zero.

            if (image_buffer.size() != image_size)
            {
                LogError("LoadUserBinary: read %lu of %lu bytes of '%s'\n",
                         (unsigned long)image_buffer.size(), (unsigned long)image_size, path.c_str());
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
            const uint64_t image_span = layout.device_base - layout.image_base;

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
            //  An embedded image is used where it lies in the kernel image.

            if (strncmp(path.c_str(), EMBEDDED_IMAGE_PREFIX, sizeof(EMBEDDED_IMAGE_PREFIX) - 1) == 0)
            {
                EmbeddedImage embedded;

                if (!FindEmbeddedImage(path.c_str() + sizeof(EMBEDDED_IMAGE_PREFIX) - 1, embedded))
                {
                    LogError("LoadUserBinary: no embedded image '%s'\n", path.c_str());
                    return Result::Failure(TaskResultCodes::USER_BINARY_NOT_FOUND);
                }

                return map(minstd::byte_view(embedded.image, embedded.size));
            }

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

    ValueResult<TaskResultCodes, LoadedDriver> LoadDriver(const minstd::string &path,
                                                          const ExpectedDriver &expected,
                                                          AddressSpace &address_space,
                                                          uint32_t process_id,
                                                          system_stats::UserStatisticsRegion *&statistics)
    {
        using Result = ValueResult<TaskResultCodes, LoadedDriver>;

        statistics = nullptr;

        return WithImage<Result>(path, [&](minstd::byte_view bytes)
        {
            const DriverFileResult file = OpenDriverFile(bytes, expected, {.keys_ = SIGNING_KEYS, .count_ = SIGNING_KEY_COUNT});

            if (!file)
            {
                LogError("Driver '%s' refused: '%s' is %s\n", expected.name_.data(), path.c_str(), ToString(file.error()).data());
                return Result::Failure(TaskResultCodes::DRIVER_REFUSED);
            }

            const auto entry = MapImage(path, file->image_.data(), file->image_.length(), address_space, process_id, &statistics);

            if (entry.Failed())
            {
                return Result::Failure(entry.ResultCode());
            }

            return Result::Success(LoadedDriver{.entry_ = entry.Value(), .grants_ = file->grants_});
        });
    }
} // namespace task