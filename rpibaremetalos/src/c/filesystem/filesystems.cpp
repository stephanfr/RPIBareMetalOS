// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem/filesystems.h"
#include "filesystem/fat32_filesystem.h"

#include "devices/emmc.h"

#include "devices/log.h"

#include <minimalcstdlib.h>
#include <__memory_resource/monotonic_buffer_resource.h>
#include <__memory_resource/polymorphic_allocator.h>

#include "os_memory_config.h"

//  Every FAT32 partition gets its own directory cache, allocated in full when it is mounted.  Leave a
//      tenth of the heap for the allocator's own rounding.

static_assert(MAX_PARTITIONS_ON_MASS_STORAGE_DEVICE * filesystems::fat32::FAT32DirectoryCache::BytesForCapacity(DEFAULT_DIRECTORY_CACHE_SIZE) <= (FILESYSTEM_CACHE_HEAP_SIZE_IN_BYTES / 10) * 9,
              "The filesystem cache heap cannot hold a full directory cache for every partition");


namespace filesystems
{

    //
    //  Global instance and accessor
    //

    SimpleSuccessOrFailure MountSDCardFilesystems()
    {
        //  Initialize the SD Card

        ExternalMassMediaController &sd_card = GetExternalMassMediaController();

        if (sd_card.Initialize() != BlockIOResultCodes::SUCCESS)
        {
            LogFatal("Unable to Initialize SD Card during OS Boot\n");
            return SimpleSuccessOrFailure::FAILURE;
        }

        //  Get the partitions on the SD card

        alignas(MassStoragePartition) uint8_t partition_buffer[sizeof(MassStoragePartition) * MAX_PARTITIONS_ON_MASS_STORAGE_DEVICE + alignof(MassStoragePartition) * MAX_PARTITIONS_ON_MASS_STORAGE_DEVICE];
        minstd::pmr::monotonic_buffer_resource partition_resource(partition_buffer, sizeof(partition_buffer), nullptr);
        minstd::pmr::polymorphic_allocator<MassStoragePartition> partition_allocator(&partition_resource);

        MassStoragePartitions partitions(partition_allocator);

        FilesystemResultCodes get_partitions_result = GetPartitions(sd_card, partitions);

        if (get_partitions_result != FilesystemResultCodes::SUCCESS)
        {
            LogFatal("Unable to load SD Card Partitions\n");
            return SimpleSuccessOrFailure::FAILURE;
        }

        //  Iterate over each partition creating a filesystem for it

        for (auto itr = partitions.begin(); itr != partitions.end(); itr++)
        {
            auto current_filesystem = fat32::FAT32Filesystem::Mount(true, itr->Name().c_str(), itr->Alias().c_str(), itr->IsBoot(), sd_card, *itr);

            if (!current_filesystem.Successful())
            {
                LogError("Unable to Mount SD Card Partition: %s\n", itr->Name().c_str());
                continue;
            }

            GetOSEntityRegistry().AddEntity(*current_filesystem);
        }

        //  Finished with Success

        return SimpleSuccessOrFailure::SUCCESS;
    }

    ReferenceResult<FilesystemResultCodes, Filesystem> GetBootFilesystem()
    {
        using Result = ReferenceResult<FilesystemResultCodes, Filesystem>;

        //  Walk through the filesystems registered with the OS and find the one marked as boot

        using uuid_node_type = minstd::list<UUID>::node_type;
        alignas(uuid_node_type) uint8_t uuid_list_buffer[sizeof(uuid_node_type) * MAX_FILESYSTEMS + alignof(uuid_node_type) * MAX_FILESYSTEMS];
        minstd::pmr::monotonic_buffer_resource uuid_list_resource(uuid_list_buffer, sizeof(uuid_list_buffer), nullptr);
        minstd::pmr::polymorphic_allocator<uuid_node_type> uuid_list_allocator(&uuid_list_resource);
        minstd::list<UUID> all_filesystems(uuid_list_allocator);

        GetOSEntityRegistry().FindEntitiesByType(OSEntityTypes::FILESYSTEM, all_filesystems);

        filesystems::Filesystem *boot_filesystem = nullptr;

        for (auto itr = all_filesystems.begin(); itr != all_filesystems.end(); itr++)
        {
            auto get_entity_result = GetOSEntityRegistry().GetEntityById(*itr);

            if (get_entity_result.Failed())
            {
                Result::Failure(FilesystemResultCodes::UNABLE_TO_FIND_BOOT_FILESYSTEM);
            }

            if (static_cast<filesystems::Filesystem &>(get_entity_result).IsBoot())
            {
                boot_filesystem = &(static_cast<filesystems::Filesystem &>(get_entity_result));
                break;
            }
        }

        //  Return failure if we didn't find a boot filesystem

        if( boot_filesystem == nullptr )
        {
            return Result::Failure(FilesystemResultCodes::UNABLE_TO_FIND_BOOT_FILESYSTEM);
        }

        //  Return the boot filesystem

        return Result::Success(*boot_filesystem);
    }

    PointerResult<FilesystemResultCodes, File> OpenOnBootPartition(const char *path)
    {
        using Result = PointerResult<FilesystemResultCodes, File>;

        auto filesystem = GetBootFilesystem();

        if (filesystem.Failed())
        {
            return Result::Failure(FilesystemResultCodes::UNABLE_TO_FIND_BOOT_FILESYSTEM);
        }

        char directory[MAX_FILENAME_LENGTH + 2] = "/";
        const char *filename = path;
        size_t length = 0;

        while ((path[length] != '\0') && (length <= MAX_FILENAME_LENGTH))
        {
            if (path[length] == '/')
            {
                filename = path + length + 1;
            }

            length++;
        }

        const size_t directory_length = static_cast<size_t>(filename - path);

        if ((length > MAX_FILENAME_LENGTH) || (*filename == '\0'))
        {
            return Result::Failure(FilesystemResultCodes::FILE_NOT_FOUND);
        }

        if (directory_length > 1)
        {
            const size_t offset = (path[0] == '/') ? 0 : 1;

            for (size_t i = 0; i < directory_length - 1; i++)
            {
                directory[offset + i] = path[i];
            }

            directory[offset + directory_length - 1] = '\0';
        }

        auto parent = filesystem->GetDirectory(minstd::fixed_string<MAX_FILENAME_LENGTH + 2>(directory));

        if (parent.Failed())
        {
            return Result::Failure(parent.ResultCode());
        }

        return parent->OpenFile(minstd::fixed_string<MAX_FILENAME_LENGTH + 1>(filename), FileModes::READ);
    }
} // namespace filesystems
