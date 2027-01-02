// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "file_service.h"

#include <__memory_resource/monotonic_buffer_resource.h>
#include <__memory_resource/polymorphic_allocator.h>

#include "filesystem/fat32_directory.h"

#include "file_path.h"

using filesystems::FilesystemResultCodes;
using filesystems::fat32::FAT32Filesystem;

namespace
{
    using path_string = minstd::fixed_string<FILESYSTEM_PATH_MAX>;
    using name_string = minstd::fixed_string<MAX_FILENAME_LENGTH>;

    FilesystemReply Reply(int32_t result)
    {
        return FilesystemReply{.result = result, .length = 0, .handle = 0, .size = 0};
    }

    FilesystemReply Reply(FilesystemResultCodes code)
    {
        switch (code)
        {
        case FilesystemResultCodes::SUCCESS:
            return Reply(FILESYSTEM_SUCCESS);

        case FilesystemResultCodes::DIRECTORY_NOT_FOUND:
        case FilesystemResultCodes::FILE_NOT_FOUND:
            return Reply(FILESYSTEM_NOT_FOUND);

        case FilesystemResultCodes::PATH_TOO_LONG:
        case FilesystemResultCodes::EMPTY_PATH:
        case FilesystemResultCodes::EMPTY_FILENAME:
        case FilesystemResultCodes::FILENAME_TOO_LONG:
        case FilesystemResultCodes::FILENAME_CONTAINS_FORBIDDEN_CHARACTERS:
        case FilesystemResultCodes::ILLEGAL_PATH:
            return Reply(FILESYSTEM_BAD_PATH);

        case FilesystemResultCodes::FILE_ALREADY_OPENED_EXCLUSIVELY:
            return Reply(FILESYSTEM_BUSY);

        case FilesystemResultCodes::FILENAME_ALREADY_IN_USE:
            return Reply(FILESYSTEM_ALREADY_EXISTS);

        case FilesystemResultCodes::DIRECTORY_NOT_EMPTY:
            return Reply(FILESYSTEM_NOT_EMPTY);

        case FilesystemResultCodes::FILE_IS_READ_ONLY:
        case FilesystemResultCodes::FILE_NOT_OPENED_FOR_WRITE:
            return Reply(FILESYSTEM_READ_ONLY);

        case FilesystemResultCodes::FAT32_DEVICE_FULL:
        case FilesystemResultCodes::FILE_TOO_LARGE:
            return Reply(FILESYSTEM_FULL);

        case FilesystemResultCodes::FAT32_UNABLE_TO_READ_FAT_TABLE_SECTOR:
        case FilesystemResultCodes::FAT32_UNABLE_TO_WRITE_FAT_TABLE_SECTOR:
        case FilesystemResultCodes::FAT32_UNABLE_TO_READ_DIRECTORY:
        case FilesystemResultCodes::FAT32_DEVICE_READ_ERROR:
        case FilesystemResultCodes::FAT32_DEVICE_WRITE_ERROR:
            return Reply(FILESYSTEM_IO_FAILED);

        default:
            return Reply(FILESYSTEM_FAILED);
        }
    }

    FilesystemReply Reply(handle_result_code code)
    {
        switch (code)
        {
        case handle_result_code::STALE_HANDLE:
            return Reply(FILESYSTEM_STALE_HANDLE);

        case handle_result_code::TOO_MANY:
            return Reply(FILESYSTEM_TOO_MANY_FILES);

        default:
            return Reply(FILESYSTEM_BAD_HANDLE);
        }
    }

    filesystems::FileModes ModeFor(uint32_t flags)
    {
        using filesystems::FileModes;

        return static_cast<FileModes>(static_cast<uint32_t>(FileModes::READ) |
                                      (((flags & FILESYSTEM_OPEN_WRITE) != 0) ? static_cast<uint32_t>(FileModes::WRITE) : 0) |
                                      (((flags & FILESYSTEM_OPEN_CREATE) != 0) ? static_cast<uint32_t>(FileModes::CREATE) : 0));
    }

    //  0, which is no file's, if it can't be told.

    uint64_t LocationOf(const filesystems::File &file)
    {
        const auto entry = file.DirectoryEntry();

        return entry.Successful() ? filesystems::fat32::FAT32OpenFileIdentity(UUID::NIL, filesystems::fat32::GetOpaqueData(*entry).directory_entry_address_).entry_location : 0;
    }

    bool IsDots(minstd::string_view name)
    {
        return (name == ".") || (name == "..");
    }

    uint32_t ClusterOf(const filesystems::FilesystemDirectory &folder)
    {
        return static_cast<uint32_t>(static_cast<const filesystems::fat32::FAT32Directory &>(folder).FirstCluster());
    }

    FolderCheck::folder_location LocationOfFolder(FAT32Filesystem &volume, minstd::string_view path)
    {
        if (path.length() > FILESYSTEM_PATH_MAX)
        {
            return minstd::nullopt;
        }

        const auto folder = volume.GetDirectory(path_string(path.data(), path.length()));

        return folder.Successful() ? FolderCheck::folder_location(ClusterOf(**folder)) : minstd::nullopt;
    }

    using FolderPointer = minstd::unique_ptr<filesystems::FilesystemDirectory>;
    using FolderResult = minstd::pointer_result<FilesystemResultCodes, filesystems::FilesystemDirectory>;

    //  The folder of an absolute path, which 'check' has followed there.  What is done next goes through the folder it returns, so it
    //      can't be another than the one that was checked.

    FolderResult EnterFolder(FAT32Filesystem &volume, minstd::string_view path, FolderCheck &check)
    {
        auto root = volume.GetRootDirectory();

        if (root.Failed())
        {
            return minstd::unexpected(root.ResultCode());
        }

        FolderPointer folder = minstd::move(*root);

        check.Enter(ClusterOf(*folder));

        for (size_t start = 1; start < path.length();)
        {
            size_t end = start;

            while ((end < path.length()) && (path[end] != '/'))
            {
                end++;
            }

            const minstd::string_view name = path.substr(start, end - start);

            //  '..' would leave a folder that 'check' takes the path to be in.

            if (name.empty() || (name.length() > MAX_FILENAME_LENGTH) || IsDots(name) || (end + 1 == path.length()))
            {
                return minstd::unexpected(FilesystemResultCodes::ILLEGAL_PATH);
            }

            auto next = folder->GetDirectory(name_string(name.data(), name.length()));

            if (next.Failed())
            {
                return minstd::unexpected(next.ResultCode());
            }

            folder = minstd::move(*next);
            check.Enter(ClusterOf(*folder));
            start = end + 1;
        }

        return minstd::move(folder);
    }

    //  The path ended at a folder short of its last.  Where a client may use nothing it always gets the same answer, so it can't tell what is there.

    FilesystemReply ReplyOnTheWay(const FolderCheck &check, bool writes, FilesystemResultCodes code)
    {
        const bool bad_path = (code == FilesystemResultCodes::ILLEGAL_PATH);

        return (bad_path || check.Allows({.writes_ = writes})) ? Reply(code) : Reply(FILESYSTEM_NOT_PERMITTED);
    }

    //  The channel's data area as the library's buffer, so a file's bytes are copied into it once.

    class DataAreaBuffer final : public minstd::buffer<uint8_t>
    {
    public:
        DataAreaBuffer(uint8_t *data, size_t capacity, size_t filled = 0)
            : data_(data),
              capacity_(capacity),
              size_(filled)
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
        size_t size_;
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

void FileService::Save(State &state) const
{
    state.layout_ = State::LAYOUT;
    state.instance_ = files_.Instance();
    state.volumes_ = volume_count_;
    state.slot_count_ = MAX_OPEN_FILES;

    for (size_t i = 0; i < MAX_OPEN_FILES; i++)
    {
        const FileTable::SlotRecord record = files_.RecordOf(i);
        const OpenFile &open = files_.ItemAt(i);

        state.slots_[i] = FileSlotState{.location_ = open.file_ ? LocationOf(*open.file_) : 0,
                                        .generation_ = record.generation_,
                                        .client_ = record.client_,
                                        .volume_ = open.volume_,
                                        .flags_ = open.flags_,
                                        .used_ = record.used_ ? 1U : 0U,
                                        .reserved_ = 0};
    }
}

bool FileService::Restore(const State &state, uint64_t length, const Deadline &deadline)
{
    //  With another number of volumes, one that failed to mount may have shifted the rest.

    if (!state.IsValid(length) || (state.volumes_ != volume_count_))
    {
        return false;
    }

    uint32_t lost = 0;

    files_.TakeOver(state.instance_);

    for (size_t i = 0; i < state.slot_count_; i++)
    {
        const FileSlotState &slot = state.slots_[i];
        const bool used = (slot.used_ != 0);

        OpenFile open = (used && !deadline.Passed()) ? Reopen(slot) : OpenFile();

        lost += (used && !open.file_) ? 1 : 0;
        files_.Restore(i, {.generation_ = slot.generation_, .client_ = slot.client_, .used_ = used}, minstd::move(open));
    }

    if (lost > 0)
    {
        LogError("%u open files were lost in a swap\n", lost);
    }

    return true;
}

//  Without its file_ if that fails.

FileService::OpenFile FileService::Reopen(const FileSlotState &slot)
{
    if (slot.location_ == 0)
    {
        return OpenFile();
    }

    auto file = volumes_[slot.volume_]->get().OpenFileAt(slot.location_, ModeFor(slot.flags_));

    if (file.Failed())
    {
        return OpenFile();
    }

    const auto size = file->Size();

    if (size.Failed())
    {
        return OpenFile();
    }

    return OpenFile{.file_ = minstd::move(*file), .size_ = *size, .position_ = 0, .volume_ = slot.volume_, .flags_ = slot.flags_};
}

//  A lost file's handle is given up here, so its slot doesn't stay taken.

FileService::FileTable::find_result FileService::FindOpen(uint32_t client, uint64_t handle)
{
    const FileTable::find_result found = files_.Find(client, handle);

    if (found && !(*found).file_)
    {
        files_.Remove(client, handle);
        return minstd::unexpected(handle_result_code::STALE_HANDLE);
    }

    return found;
}

FilesystemReply FileService::Serve(uint32_t client, const ClientScopes &scopes, const FilesystemRequest &request, uint64_t data_length)
{
    if ((request.path_length > FILESYSTEM_PATH_MAX) || (request.new_name_length > FILESYSTEM_PATH_MAX - request.path_length) || (request.length > FILESYSTEM_DATA_SIZE))
    {
        return Reply(FILESYSTEM_BAD_REQUEST);
    }

    const minstd::string_view path(request.path, request.path_length);
    const minstd::string_view new_name(request.path + request.path_length, request.new_name_length);

    switch (request.operation)
    {
    case FILESYSTEM_READ:
        return Read(client, request);

    case FILESYSTEM_WRITE:
        return Write(client, request, data_length);

    case FILESYSTEM_CLOSE:
        return Close(client, request.handle);

    case FILESYSTEM_VOLUME:
    case FILESYSTEM_OPEN:
    case FILESYSTEM_LIST:
    case FILESYSTEM_CREATE_DIRECTORY:
    case FILESYSTEM_DELETE_FILE:
    case FILESYSTEM_DELETE_DIRECTORY:
    case FILESYSTEM_RENAME_FILE:
    case FILESYSTEM_RENAME_DIRECTORY:
        break;

    default:
        return Reply(FILESYSTEM_BAD_REQUEST);
    }

    if (request.volume >= volume_count_)
    {
        return Reply(FILESYSTEM_NO_SUCH_VOLUME);
    }

    if (HasControlCharacter(path) || HasControlCharacter(new_name) || (new_name.find('/') != minstd::string_view::npos))
    {
        return Reply(FILESYSTEM_BAD_PATH);
    }

    switch (request.operation)
    {
    case FILESYSTEM_VOLUME:
        return MayUseVolume(scopes, request.volume) ? NameVolume(volumes_[request.volume]->get()) : Reply(FILESYSTEM_NOT_PERMITTED);

    case FILESYSTEM_OPEN:
        return Open(client, scopes, request.volume, path, request.flags);

    case FILESYSTEM_LIST:
        return List(scopes, request.volume, path, request.offset);

    default:
        return Change(scopes, request.operation, request.volume, path, new_name);
    }
}

FilesystemReply FileService::NameVolume(FAT32Filesystem &volume)
{
    const minstd::string &name = volume.Name();

    memcpy(data_, name.c_str(), name.length());

    return FilesystemReply{.result = FILESYSTEM_SUCCESS, .length = static_cast<uint32_t>(name.length()), .handle = 0, .size = 0};
}

FolderCheck FileService::CheckFor(const ClientScopes &scopes, uint32_t volume)
{
    return FolderCheck(scopes, volume, [this, volume](minstd::string_view path) { return LocationOfFolder(volumes_[volume]->get(), path); });
}

FilesystemReply FileService::Open(uint32_t client, const ClientScopes &scopes, uint32_t volume, minstd::string_view path, uint32_t flags)
{
    if ((flags & ~FILESYSTEM_OPEN_FLAGS) != 0)
    {
        return Reply(FILESYSTEM_BAD_REQUEST);
    }

    const minstd::optional<SplitPath> split = SplitPath::From(path);

    if (!split || (split->name_.length() > MAX_FILENAME_LENGTH) || IsDots(split->name_))
    {
        return Reply(FILESYSTEM_BAD_PATH);
    }

    FolderCheck check = CheckFor(scopes, volume);
    const FolderUse use = {.writes_ = (flags != 0), .item_ = true};
    FolderResult directory = EnterFolder(volumes_[volume]->get(), split->directory_, check);

    if (!directory)
    {
        return ReplyOnTheWay(check, use.writes_, directory.error());
    }

    if (!check.Allows(use))
    {
        return Reply(FILESYSTEM_NOT_PERMITTED);
    }

    if (!check.Allows({.writes_ = use.writes_, .item_ = true, .open_files_ = static_cast<uint32_t>(files_.CountOf(client)) + 1}))
    {
        return Reply(FILESYSTEM_TOO_MANY_FILES);
    }

    auto file = (*directory)->OpenFile(name_string(split->name_.data(), split->name_.length()), ModeFor(flags));

    if (file.Failed())
    {
        return Reply(file.ResultCode());
    }

    const auto size = file->Size();

    if (size.Failed())
    {
        return Reply(size.ResultCode());
    }

    const auto handle = files_.Add(client, OpenFile{.file_ = minstd::move(*file), .size_ = *size, .position_ = 0, .volume_ = volume, .flags_ = flags});

    if (!handle)
    {
        return Reply(handle.error());
    }

    return FilesystemReply{.result = FILESYSTEM_SUCCESS, .length = 0, .handle = *handle, .size = *size};
}

FilesystemReply FileService::Read(uint32_t client, const FilesystemRequest &request)
{
    const auto found = FindOpen(client, request.handle);

    if (!found)
    {
        return Reply(found.error());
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
            return Reply(sought);
        }
    }

    DataAreaBuffer buffer(data_, request.length);
    const FilesystemResultCodes read = open.file_->Read(buffer);

    //  A failed read leaves the file's own position anywhere: the next one seeks.

    if (read != FilesystemResultCodes::SUCCESS)
    {
        open.position_ = UINT64_MAX;
        return Reply(read);
    }

    open.position_ = request.offset + buffer.size();
    reply.length = static_cast<uint32_t>(buffer.size());

    return reply;
}

FilesystemReply FileService::Write(uint32_t client, const FilesystemRequest &request, uint64_t data_length)
{
    const auto found = FindOpen(client, request.handle);

    if (!found)
    {
        return Reply(found.error());
    }

    OpenFile &open = *found;

    if ((open.flags_ & FILESYSTEM_OPEN_WRITE) == 0)
    {
        return Reply(FILESYSTEM_READ_ONLY);
    }

    //  FAT32 has no holes, so a file only grows from its end.

    if ((data_length != request.length) || (request.offset > open.size_))
    {
        return Reply(FILESYSTEM_BAD_REQUEST);
    }

    FilesystemResultCodes result = (request.offset == open.position_) ? FilesystemResultCodes::SUCCESS : open.file_->Seek(static_cast<uint32_t>(request.offset));

    if (result == FilesystemResultCodes::SUCCESS)
    {
        result = open.file_->Write(DataAreaBuffer(data_, request.length, request.length));
    }

    if (result != FilesystemResultCodes::SUCCESS)
    {
        open.position_ = UINT64_MAX;
        return Reply(result);
    }

    open.position_ = request.offset + request.length;
    open.size_ = minstd::max(open.size_, open.position_);

    return FilesystemReply{.result = FILESYSTEM_SUCCESS, .length = 0, .handle = request.handle, .size = open.size_};
}

//  Every change is to the directory that the path's last name is in, so the folder of a client's scope isn't the client's to change.

FilesystemReply FileService::Change(const ClientScopes &scopes, uint32_t operation, uint32_t volume, minstd::string_view path, minstd::string_view new_name)
{
    const minstd::optional<SplitPath> split = SplitPath::From(path);

    if (!split || (split->name_.length() > MAX_FILENAME_LENGTH) || (new_name.length() > MAX_FILENAME_LENGTH) || IsDots(split->name_) || IsDots(new_name))
    {
        return Reply(FILESYSTEM_BAD_PATH);
    }

    FolderCheck check = CheckFor(scopes, volume);
    FolderResult entered = EnterFolder(volumes_[volume]->get(), split->directory_, check);

    if (!entered)
    {
        return ReplyOnTheWay(check, true, entered.error());
    }

    if (!check.Allows({.writes_ = true, .item_ = true}))
    {
        return Reply(FILESYSTEM_NOT_PERMITTED);
    }

    filesystems::FilesystemDirectory &directory = **entered;
    const name_string name(split->name_.data(), split->name_.length());
    const name_string to(new_name.data(), new_name.length());

    switch (operation)
    {
    case FILESYSTEM_CREATE_DIRECTORY:
    {
        const auto created = directory.CreateDirectory(name);

        return Reply(created.ResultCode());
    }

    case FILESYSTEM_DELETE_FILE:
        return Reply(directory.DeleteFile(name));

    case FILESYSTEM_DELETE_DIRECTORY:
    {
        auto doomed = directory.GetDirectory(name);

        return Reply(doomed.Failed() ? doomed.ResultCode() : doomed->RemoveDirectory());
    }

    case FILESYSTEM_RENAME_FILE:
        return Reply(directory.RenameFile(name, to));

    default:
        return Reply(directory.RenameDirectory(name, to));
    }
}

FilesystemReply FileService::Close(uint32_t client, uint64_t handle)
{
    const auto found = FindOpen(client, handle);

    if (!found)
    {
        return Reply(found.error());
    }

    files_.Remove(client, handle);

    return Reply(FILESYSTEM_SUCCESS);
}

FilesystemReply FileService::List(const ClientScopes &scopes, uint32_t volume, minstd::string_view path, uint64_t first)
{
    using filesystems::FilesystemDirectoryEntry;
    using filesystems::FilesystemDirectoryVisitorCallbackStatus;

    if (path.empty() || (path[0] != '/'))
    {
        return Reply(FILESYSTEM_BAD_PATH);
    }

    FolderCheck check = CheckFor(scopes, volume);
    FolderResult directory = EnterFolder(volumes_[volume]->get(), path, check);

    if (!directory)
    {
        return ReplyOnTheWay(check, false, directory.error());
    }

    if (!check.Allows({}))
    {
        return Reply(FILESYSTEM_NOT_PERMITTED);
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

    const FilesystemResultCodes visited = (*directory)->VisitDirectory(visit);

    if (visited != FilesystemResultCodes::SUCCESS)
    {
        return Reply(visited);
    }

    return FilesystemReply{.result = FILESYSTEM_SUCCESS, .length = length, .handle = 0, .size = 0};
}
