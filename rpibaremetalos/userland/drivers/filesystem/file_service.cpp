// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "file_service.h"

#include <__memory_resource/monotonic_buffer_resource.h>
#include <__memory_resource/polymorphic_allocator.h>

#include "file_path.h"

using filesystems::FilesystemResultCodes;
using filesystems::fat32::FAT32Filesystem;

namespace
{
    using path_string = minstd::fixed_string<FILESYSTEM_PATH_MAX>;
    using name_string = minstd::fixed_string<MAX_FILENAME_LENGTH>;

    FilesystemReply Failure(int32_t result)
    {
        return FilesystemReply{.result = result, .length = 0, .handle = 0, .size = 0};
    }

    FilesystemReply Failure(FilesystemResultCodes code)
    {
        switch (code)
        {
        case FilesystemResultCodes::DIRECTORY_NOT_FOUND:
        case FilesystemResultCodes::FILE_NOT_FOUND:
            return Failure(FILESYSTEM_NOT_FOUND);

        case FilesystemResultCodes::PATH_TOO_LONG:
        case FilesystemResultCodes::EMPTY_PATH:
        case FilesystemResultCodes::EMPTY_FILENAME:
        case FilesystemResultCodes::FILENAME_TOO_LONG:
        case FilesystemResultCodes::FILENAME_CONTAINS_FORBIDDEN_CHARACTERS:
        case FilesystemResultCodes::ILLEGAL_PATH:
            return Failure(FILESYSTEM_BAD_PATH);

        case FilesystemResultCodes::FILE_ALREADY_OPENED_EXCLUSIVELY:
            return Failure(FILESYSTEM_BUSY);

        case FilesystemResultCodes::FAT32_UNABLE_TO_READ_FAT_TABLE_SECTOR:
        case FilesystemResultCodes::FAT32_UNABLE_TO_READ_DIRECTORY:
        case FilesystemResultCodes::FAT32_DEVICE_READ_ERROR:
            return Failure(FILESYSTEM_IO_FAILED);

        default:
            return Failure(FILESYSTEM_FAILED);
        }
    }

    FilesystemReply Failure(handle_result_code code)
    {
        switch (code)
        {
        case handle_result_code::STALE_HANDLE:
            return Failure(FILESYSTEM_STALE_HANDLE);

        case handle_result_code::TOO_MANY:
            return Failure(FILESYSTEM_TOO_MANY_FILES);

        default:
            return Failure(FILESYSTEM_BAD_HANDLE);
        }
    }

    //  The channel's data area as the library's buffer, so a file's bytes are copied into it once.

    class DataAreaBuffer final : public minstd::buffer<uint8_t>
    {
    public:
        DataAreaBuffer(uint8_t *data, size_t capacity)
            : data_(data),
              capacity_(capacity)
        {
        }

        size_t buffer_size() const override
        {
            return capacity_;
        }

        size_t size() const override
        {
            return size_;
        }

        size_t space_remaining() const override
        {
            return capacity_ - size_;
        }

        void clear() override
        {
            size_ = 0;
        }

        uint8_t &operator[](size_t index) override
        {
            return data_[index];
        }

        const uint8_t &operator[](size_t index) const override
        {
            return data_[index];
        }

        uint8_t *data() override
        {
            return data_;
        }

        const uint8_t *data() const override
        {
            return data_;
        }

        size_t append(uint8_t element) override
        {
            return append(&element, 1);
        }

        size_t append(const uint8_t *block, size_t length) override
        {
            const size_t appended = minstd::min(space_remaining(), length);

            memcpy(data_ + size_, block, appended);
            size_ += appended;

            return appended;
        }

        void pop_back() override
        {
            size_ -= (size_ > 0) ? 1 : 0;
        }

    private:
        uint8_t *const data_;
        const size_t capacity_;
        size_t size_ = 0;
    };
} // namespace

bool FileService::Mount()
{
    using filesystems::MassStoragePartition;

    alignas(MassStoragePartition) uint8_t storage[(sizeof(MassStoragePartition) + alignof(MassStoragePartition)) * MAX_PARTITIONS_ON_MASS_STORAGE_DEVICE];
    minstd::pmr::monotonic_buffer_resource resource(storage, sizeof(storage), nullptr);
    minstd::pmr::polymorphic_allocator<MassStoragePartition> allocator(&resource);
    filesystems::MassStoragePartitions partitions(allocator);

    if (filesystems::GetPartitions(card_, partitions) != FilesystemResultCodes::SUCCESS)
    {
        return false;
    }

    for (auto partition = partitions.begin(); partition != partitions.end(); partition++)
    {
        auto mounted = FAT32Filesystem::Mount(true, partition->Name().c_str(), partition->Alias().c_str(), partition->IsBoot(), card_, *partition);

        if (mounted.Failed())
        {
            LogError("volume '%s' was not mounted\n", partition->Name().c_str());

            //  The volumes after it would take its number.

            if (partition->IsBoot())
            {
                return false;
            }

            continue;
        }

        FAT32Filesystem &volume = **mounted;

        if (GetOSEntityRegistry().AddEntity(*mounted) == OSEntityRegistryResultCodes::SUCCESS)
        {
            volumes_[volume_count_++] = Volume(volume);
        }
    }

    return volume_count_ > 0;
}

FilesystemReply FileService::Serve(uint32_t client, const FilesystemRequest &request)
{
    if ((request.path_length > FILESYSTEM_PATH_MAX) || (request.length > FILESYSTEM_DATA_SIZE))
    {
        return Failure(FILESYSTEM_BAD_REQUEST);
    }

    const minstd::string_view path(request.path, request.path_length);

    switch (request.operation)
    {
    case FILESYSTEM_READ:
        return Read(client, request);

    case FILESYSTEM_CLOSE:
        return Close(client, request.handle);

    case FILESYSTEM_VOLUME:
    case FILESYSTEM_OPEN:
    case FILESYSTEM_LIST:
        break;

    default:
        return Failure(FILESYSTEM_BAD_REQUEST);
    }

    if (request.volume >= volume_count_)
    {
        return Failure(FILESYSTEM_NO_SUCH_VOLUME);
    }

    FAT32Filesystem &volume = volumes_[request.volume]->get();

    switch (request.operation)
    {
    case FILESYSTEM_VOLUME:
        return NameVolume(volume);

    case FILESYSTEM_OPEN:
        return Open(client, volume, path);

    default:
        return List(volume, path, request.offset);
    }
}

FilesystemReply FileService::NameVolume(FAT32Filesystem &volume)
{
    const minstd::string &name = volume.Name();

    memcpy(data_, name.c_str(), name.length());

    return FilesystemReply{.result = FILESYSTEM_SUCCESS, .length = static_cast<uint32_t>(name.length()), .handle = 0, .size = 0};
}

FilesystemReply FileService::Open(uint32_t client, FAT32Filesystem &volume, minstd::string_view path)
{
    const minstd::optional<SplitPath> split = SplitPath::From(path);

    if (!split || (split->name_.length() > MAX_FILENAME_LENGTH))
    {
        return Failure(FILESYSTEM_BAD_PATH);
    }

    auto directory = volume.GetDirectory(path_string(split->directory_.data(), split->directory_.length()));

    if (directory.Failed())
    {
        return Failure(directory.ResultCode());
    }

    auto file = directory->OpenFile(name_string(split->name_.data(), split->name_.length()), filesystems::FileModes::READ);

    if (file.Failed())
    {
        return Failure(file.ResultCode());
    }

    const auto size = file->Size();

    if (size.Failed())
    {
        return Failure(size.ResultCode());
    }

    const auto handle = files_.Add(client, OpenFile{.file_ = minstd::move(*file), .size_ = *size, .position_ = 0});

    if (!handle)
    {
        return Failure(handle.error());
    }

    return FilesystemReply{.result = FILESYSTEM_SUCCESS, .length = 0, .handle = *handle, .size = *size};
}

FilesystemReply FileService::Read(uint32_t client, const FilesystemRequest &request)
{
    const auto found = files_.Find(client, request.handle);

    if (!found)
    {
        return Failure(found.error());
    }

    OpenFile &open = *found;
    FilesystemReply reply = {.result = FILESYSTEM_SUCCESS, .length = 0, .handle = request.handle, .size = open.size_};

    if ((request.offset >= open.size_) || (request.length == 0))
    {
        return reply;
    }

    if (request.offset != open.position_)
    {
        const FilesystemResultCodes sought = open.file_->Seek(static_cast<uint32_t>(request.offset));

        if (sought != FilesystemResultCodes::SUCCESS)
        {
            open.position_ = UINT64_MAX;
            return Failure(sought);
        }
    }

    DataAreaBuffer buffer(data_, request.length);
    const FilesystemResultCodes read = open.file_->Read(buffer);

    //  A failed read leaves the file's own position anywhere: the next one seeks.

    if (read != FilesystemResultCodes::SUCCESS)
    {
        open.position_ = UINT64_MAX;
        return Failure(read);
    }

    open.position_ = request.offset + buffer.size();
    reply.length = static_cast<uint32_t>(buffer.size());

    return reply;
}

FilesystemReply FileService::Close(uint32_t client, uint64_t handle)
{
    const handle_result_code removed = files_.Remove(client, handle);

    return (removed == handle_result_code::SUCCESS) ? Failure(FILESYSTEM_SUCCESS) : Failure(removed);
}

FilesystemReply FileService::List(FAT32Filesystem &volume, minstd::string_view path, uint64_t first)
{
    using filesystems::FilesystemDirectoryEntry;
    using filesystems::FilesystemDirectoryVisitorCallbackStatus;

    if (path.empty() || (path[0] != '/'))
    {
        return Failure(FILESYSTEM_BAD_PATH);
    }

    auto directory = volume.GetDirectory(path_string(path.data(), path.length()));

    if (directory.Failed())
    {
        return Failure(directory.ResultCode());
    }

    uint64_t index = 0;
    uint32_t length = 0;

    auto visit = [&](const FilesystemDirectoryEntry &entry)
    {
        if (index++ < first)
        {
            return FilesystemDirectoryVisitorCallbackStatus::NEXT;
        }

        if (length + sizeof(FilesystemEntry) > FILESYSTEM_DATA_SIZE)
        {
            return FilesystemDirectoryVisitorCallbackStatus::FINISHED;
        }

        FilesystemEntry &out = *reinterpret_cast<FilesystemEntry *>(data_ + length);

        memset(&out, 0, sizeof(out));
        out.type = entry.IsDirectory() ? FILESYSTEM_ENTRY_DIRECTORY : FILESYSTEM_ENTRY_FILE;
        out.attributes = entry.Attributes();
        out.size = entry.Size();
        strlcpy(out.name, entry.Name().c_str(), sizeof(out.name));

        length += sizeof(FilesystemEntry);

        return FilesystemDirectoryVisitorCallbackStatus::NEXT;
    };

    const FilesystemResultCodes visited = directory->VisitDirectory(visit);

    if (visited != FilesystemResultCodes::SUCCESS)
    {
        return Failure(visited);
    }

    return FilesystemReply{.result = FILESYSTEM_SUCCESS, .length = length, .handle = 0, .size = 0};
}
