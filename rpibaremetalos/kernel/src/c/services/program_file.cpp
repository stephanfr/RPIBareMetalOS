// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/program_file.h"

#include <stddef.h>

#include "services/record_entries.h"
#include "task/channel_scopes.h"
#include "task/system_groups.h"
#include "uapi/program_record.h"
#include "uapi/user_devices.h"

namespace
{
    using minstd::byte_view;
    using minstd::string_view;
    using Code = ProgramFileResultCodes;

    static_assert(PROGRAM_FILE_RECORD_OFFSET == SIGNED_IMAGE_HEADER_SIZE, "the record follows the signed-image header");
    static_assert((PROGRAM_NAME_LENGTH == CHANNEL_NAME_LENGTH) && (PROGRAM_NAME_LENGTH == DEVICE_NAME_LENGTH), "one length for every name");

    constexpr uint64_t HEAP_PAGE = 4096;

    bool AllZero(byte_view bytes)
    {
        for (size_t i = 0; i < bytes.length(); i++)
        {
            if (bytes[i] != 0)
            {
                return false;
            }
        }

        return true;
    }

    //  What a program of a kind may have at all, whatever the kernel keeps for the program of its name.

    constexpr bool KindMayHave(ProgramKind kind, uint32_t entry_type)
    {
        switch (entry_type)
        {
        case PROGRAM_ENTRY_DEVICE:
            return kind == ProgramKind::DRIVER;
        case PROGRAM_ENTRY_SERVE:
            return kind != ProgramKind::APPLICATION;
        case PROGRAM_ENTRY_CHANNEL:
            return true;
        case PROGRAM_ENTRY_SYSTEM:
            return kind != ProgramKind::DRIVER;
        case PROGRAM_ENTRY_RUN:
            return kind != ProgramKind::APPLICATION;
        default:
            return false;
        }
    }

    //  Of a channel's server.  'shape' gets what it says of the channel.

    Code ReadServersAttributes(byte_view attributes, ChannelShape &shape)
    {
        bool understands = false;
        bool shaped = false;

        for (AttributeReader reader(attributes); !reader.Done();)
        {
            const AttributeReader::Result attribute = reader.Next();

            if (!attribute)
            {
                return Code::MALFORMED;
            }

            if (attribute->name_ == string_view(PROGRAM_ATTRIBUTE_UNDERSTANDS))
            {
                if (understands || (attribute->value_type_ != PROGRAM_VALUE_TEXT) || !IsListOfAttributes(attribute->text_))
                {
                    return Code::MALFORMED;
                }

                understands = true;
                continue;
            }

            const bool rings = attribute->name_ == string_view(PROGRAM_ATTRIBUTE_RINGS);

            if (!rings && (attribute->name_ != string_view(PROGRAM_ATTRIBUTE_DATA_SIZE)))
            {
                return Code::UNKNOWN_ATTRIBUTE;
            }

            if (shaped || (attribute->value_type_ != (rings ? PROGRAM_VALUE_NONE : PROGRAM_VALUE_NUMBER)) || (!rings && !IsChannelDataSize(attribute->number_)))
            {
                return Code::MALFORMED;
            }

            shape = rings ? PACKET_RINGS : ChannelShape{.data_size_ = attribute->number_};
            shaped = true;
        }

        return Code::SUCCESS;
    }

    //  The kernel's own attributes go into 'grant'.  A channel's others are for its server, which isn't known here: see ChannelScopes.

    Code ReadAttributes(const RecordEntry &entry, ChannelGrant &grant)
    {
        bool servers = false;

        for (AttributeReader reader(entry.attributes_); !reader.Done();)
        {
            const AttributeReader::Result attribute = reader.Next();

            if (!attribute)
            {
                return Code::MALFORMED;
            }

            if (entry.type_ != PROGRAM_ENTRY_CHANNEL)
            {
                return Code::UNKNOWN_ATTRIBUTE;
            }

            if (!IsKernelsAttribute(attribute->name_))
            {
                servers = true;
                continue;
            }

            if (attribute->value_type_ != PROGRAM_VALUE_NONE)
            {
                return Code::UNKNOWN_ATTRIBUTE;
            }

            (attribute->name_ == string_view(PROGRAM_ATTRIBUTE_RINGS) ? grant.rings_ : grant.restart_server_) = true;
        }

        return (grant.rings_ && servers) ? Code::UNKNOWN_ATTRIBUTE : Code::SUCCESS;
    }

    Code AddRunOption(ProgramGrants &grants, const RecordEntry &entry)
    {
        if (!entry.attributes_.empty())
        {
            return Code::UNKNOWN_ATTRIBUTE;
        }

        if (entry.name_ == string_view(PROGRAM_RUN_AT_BOOT))
        {
            grants.at_boot_ = true;
        }
        else if (entry.name_ == string_view(PROGRAM_RUN_BACKGROUND))
        {
            grants.background_ = true;
        }
        else
        {
            return Code::UNKNOWN_GRANT;
        }

        return Code::SUCCESS;
    }

    Code AddServedChannel(GrantTable &table, const RecordEntry &entry)
    {
        ChannelShape shape;

        if (const Code read = ReadServersAttributes(entry.attributes_, shape); read != Code::SUCCESS)
        {
            return read;
        }

        const minstd::optional<ChannelId> channel = FindOrAddChannel(entry.name_);

        if (!channel)
        {
            return Code::NO_MEMORY;
        }

        //  The kernel's own code goes by the shape of a channel of the system's.

        if (IsSystemChannel(*channel) && (shape != ChannelShape()))
        {
            return Code::OTHER_CHANNEL_SHAPE;
        }

        return table.Add(ChannelGrant{.channel_ = *channel, .serves_ = true}) ? Code::SUCCESS : Code::GRANT_NOT_ALLOWED;
    }

    //  What the entry asks for, added to 'grants'.

    Code AddGrant(ProgramGrants &grants, const RecordEntry &entry, ProgramKind kind)
    {
        if ((entry.type_ < PROGRAM_ENTRY_DEVICE) || (entry.type_ > PROGRAM_ENTRY_RUN))
        {
            return Code::UNKNOWN_GRANT;
        }

        if (!KindMayHave(kind, entry.type_))
        {
            return Code::GRANT_NOT_ALLOWED;
        }

        if (entry.type_ == PROGRAM_ENTRY_RUN)
        {
            return AddRunOption(grants, entry);
        }

        if (entry.type_ == PROGRAM_ENTRY_SERVE)
        {
            return AddServedChannel(grants.table_, entry);
        }

        ChannelGrant grant = {.channel_ = ChannelId::NONE};

        if (const Code read = ReadAttributes(entry, grant); read != Code::SUCCESS)
        {
            return read;
        }

        if (entry.type_ == PROGRAM_ENTRY_CHANNEL)
        {
            const minstd::optional<ChannelId> channel = FindOrAddChannel(entry.name_);

            if (!channel)
            {
                return Code::NO_MEMORY;
            }

            grant.channel_ = *channel;

            return grants.table_.Add(grant) ? Code::SUCCESS : Code::GRANT_NOT_ALLOWED;
        }

        if (entry.type_ == PROGRAM_ENTRY_DEVICE)
        {
            const minstd::optional<UserDeviceId> device = FindUserDeviceId(entry.name_);

            return !device ? Code::UNKNOWN_GRANT : (grants.table_.Add(*device) ? Code::SUCCESS : Code::GRANT_NOT_ALLOWED);
        }

        const minstd::optional<SystemGroup> group = FindSystemGroup(entry.name_);

        if (!group)
        {
            return Code::UNKNOWN_GRANT;
        }

        grants.table_.Add(*group);

        return Code::SUCCESS;
    }

    //  Of the grants, what the entries give.

    ProgramGrantsResult GrantsOf(byte_view entries, ProgramKind kind)
    {
        ProgramGrants grants;
        uint32_t count = 0;

        for (EntryReader reader(entries); !reader.Done();)
        {
            const EntryReader::Result entry = reader.Next();

            if (!entry || (++count > PROGRAM_RECORD_MAX_ENTRIES))
            {
                return minstd::unexpected(Code::MALFORMED);
            }

            if (const Code added = AddGrant(grants, *entry, kind); added != Code::SUCCESS)
            {
                return minstd::unexpected(added);
            }
        }

        return grants;
    }

    bool Within(const GrantTable &asked, const ProgramLimits &most)
    {
        for (const UserDeviceId device : asked.Devices())
        {
            if (!most.devices_.Contains(device))
            {
                return false;
            }
        }

        const bool serves = asked.Served().ForEach([&most](ChannelId id) { return most.serves_.Contains(id) || (most.serves_any_other_ && !IsSystemChannel(id)); });
        const bool calls = asked.Called().ForEach([&most](ChannelId id) { return most.calls_.Contains(id) || !IsSystemChannel(id); });

        return serves && calls && most.system_.Contains(asked.System());
    }

    //  Of each channel that has one: callers go by it, also during a swap.

    bool KeepsShapes(const ProgramGrants &grants)
    {
        return grants.table_.Served().ForEach([&grants](ChannelId id)
                                              {
                                                  const minstd::optional<ChannelShape> shape = ShapeOfChannel(id);

                                                  return IsSystemChannel(id) || !shape || (*shape == ShapeByServer(grants.entries_, ChannelName(id)));
                                              });
    }

    struct NamedGrants
    {
        string_view name_;
        ProgramGrants grants_;
    };

    using NamedGrantsResult = minstd::value_result<Code, NamedGrants>;

    //  All that doesn't depend on what the kernel knows of the program.  Without an 'expected' name, whatever name the record has.

    NamedGrantsResult ReadRecord(byte_view record, ProgramKind kind, minstd::optional<string_view> expected, const ProgramLimits &most)
    {
        if ((record.length() != sizeof(ProgramRecord)) || (record.le32(offsetof(ProgramRecord, magic_)) != PROGRAM_RECORD_MAGIC))
        {
            return minstd::unexpected(Code::MALFORMED);
        }

        if (record.le32(offsetof(ProgramRecord, abi_version_)) != USER_ABI_VERSION)
        {
            return minstd::unexpected(Code::WRONG_ABI);
        }

        const byte_view entries = record.subview(offsetof(ProgramRecord, entries_));
        const size_t entries_size = record.le32(offsetof(ProgramRecord, entries_size_));

        if ((entries_size > entries.length()) || !AllZero(entries.subview(entries_size)))
        {
            return minstd::unexpected(Code::MALFORMED);
        }

        if (record.le32(offsetof(ProgramRecord, kind_)) != static_cast<uint32_t>(kind))
        {
            return minstd::unexpected(Code::WRONG_KIND);
        }

        const RecordNameResult name = RecordName(record.subview(offsetof(ProgramRecord, name_), PROGRAM_NAME_LENGTH));

        if (!name)
        {
            return minstd::unexpected(Code::MALFORMED);
        }

        if (expected && (*name != *expected))
        {
            return minstd::unexpected(Code::WRONG_PROGRAM);
        }

        const ProgramGrantsResult asked = GrantsOf(entries.first(entries_size), kind);

        if (!asked)
        {
            return minstd::unexpected(asked.error());
        }

        ProgramGrants grants = *asked;

        grants.entries_ = entries.first(entries_size);
        grants.max_heap_ = record.le64(offsetof(ProgramRecord, max_heap_));

        if ((grants.max_heap_ % HEAP_PAGE) != 0)
        {
            return minstd::unexpected(Code::MALFORMED);
        }

        if (((kind == ProgramKind::DRIVER) && (grants.max_heap_ != 0)) || (grants.max_heap_ > most.max_heap_) || !Within(grants.table_, most))
        {
            return minstd::unexpected(Code::GRANT_NOT_ALLOWED);
        }

        return NamedGrants{.name_ = *name, .grants_ = grants};
    }

    Code FromSignedImageResult(SignedImageResult result)
    {
        switch (result)
        {
        case SIGNED_IMAGE_SUCCESS:
            return Code::SUCCESS;
        case SIGNED_IMAGE_TOO_OLD:
            return Code::TOO_OLD;
        case SIGNED_IMAGE_UNKNOWN_KEY:
        case SIGNED_IMAGE_BAD_SIGNATURE:
            return Code::BAD_SIGNATURE;
        default:
            return Code::NOT_SIGNED;
        }
    }

    using SignedFileResult = minstd::value_result<Code, SignedImageInfo>;

    SignedFileResult CheckSignature(byte_view file, uint32_t minimum_version, const TrustedKeys &keys)
    {
        const SignedImagePolicy policy = {.type = SIGNED_IMAGE_TYPE_PROGRAM,
                                          .header_offset = 0,
                                          .minimum_version = minimum_version,
                                          .key_count = keys.count_,
                                          .keys = keys.keys_};
        SignedImageInfo info = {};
        const SignedImageResult verified = SignedImageVerify(file.data(), file.length(), &policy, &info);

        if (verified != SIGNED_IMAGE_SUCCESS)
        {
            return minstd::unexpected(FromSignedImageResult(verified));
        }

        if (info.length <= PROGRAM_FILE_IMAGE_OFFSET)
        {
            return minstd::unexpected(Code::MALFORMED);
        }

        return info;
    }

    byte_view RecordOf(byte_view file)
    {
        return file.subview(PROGRAM_FILE_RECORD_OFFSET, sizeof(ProgramRecord));
    }

    ProgramFile FileWith(byte_view file, const SignedImageInfo &info, const ProgramGrants &grants)
    {
        return {.version_ = info.image_version, .grants_ = grants, .image_ = file.first(info.length).subview(PROGRAM_FILE_IMAGE_OFFSET)};
    }
} // namespace

ProgramLimits LimitsOfKind(ProgramKind kind)
{
    ProgramLimits most = {.serves_any_other_ = true};

    for (uint32_t id = 0; id < static_cast<uint32_t>(UserDeviceId::COUNT); id++)
    {
        most.devices_.Add(static_cast<UserDeviceId>(id));
    }

    for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
    {
        most.calls_.Add(channel.id_);
    }

    if (kind == ProgramKind::SERVICE)
    {
        most.max_heap_ = S_USER_HEAP_TOP - S_USER_HEAP_BASE;
        most.system_ = MANAGEMENT_GROUPS | SystemGroups(SystemGroup::INSPECT, SystemGroup::CONSOLE_INPUT);
    }

    return most;
}

ProgramFileResult OpenProgramFile(byte_view file, const ExpectedProgram &expected, const TrustedKeys &keys)
{
    const SignedFileResult checked = CheckSignature(file, expected.minimum_version_, keys);

    if (!checked)
    {
        return minstd::unexpected(checked.error());
    }

    const ProgramGrantsResult grants = CheckProgramRecord(RecordOf(file), expected);

    if (!grants)
    {
        return minstd::unexpected(grants.error());
    }

    return FileWith(file, *checked, *grants);
}

ProgramGrantsResult CheckProgramRecord(byte_view record, const ExpectedProgram &expected)
{
    const NamedGrantsResult read = ReadRecord(record, expected.kind_, expected.name_, expected.most_);

    if (!read)
    {
        return minstd::unexpected(read.error());
    }

    if (!KeepsShapes(read->grants_))
    {
        return minstd::unexpected(Code::OTHER_CHANNEL_SHAPE);
    }

    return read->grants_;
}

NewProgramFileResult OpenNewProgramFile(byte_view file, ProgramKind kind, const TrustedKeys &keys)
{
    const SignedFileResult checked = CheckSignature(file, 1, keys);

    if (!checked)
    {
        return minstd::unexpected(checked.error());
    }

    const NamedGrantsResult read = ReadRecord(RecordOf(file), kind, minstd::nullopt, LimitsOfKind(kind));

    if (!read)
    {
        return minstd::unexpected(read.error());
    }

    return NewProgramFile{.name_ = read->name_, .kind_ = kind, .file_ = FileWith(file, *checked, read->grants_)};
}

ChannelShape ShapeByServer(byte_view entries, string_view channel)
{
    ChannelShape shape;

    for (EntryReader reader(entries); !reader.Done();)
    {
        const EntryReader::Result entry = reader.Next();

        if (!entry)
        {
            break;
        }

        if ((entry->type_ == PROGRAM_ENTRY_SERVE) && (entry->name_ == channel))
        {
            static_cast<void>(ReadServersAttributes(entry->attributes_, shape));
            break;
        }
    }

    return shape;
}

program_file_name FileNameOf(string_view program, ProgramKind kind)
{
    program_file_name name;

    for (size_t i = 0; i < program.length(); i++)
    {
        name.push_back((program[i] == '-') ? '_' : program[i]);
    }

    name += (kind == ProgramKind::DRIVER) ? ".drv" : ((kind == ProgramKind::SERVICE) ? ".svc" : ".exe");

    return name;
}

string_view ToString(ProgramFileResultCodes code)
{
    switch (code)
    {
    case Code::SUCCESS:
        return "accepted";
    case Code::NOT_SIGNED:
        return "not the signed file of a driver or service";
    case Code::TOO_OLD:
        return "older than this kernel accepts";
    case Code::BAD_SIGNATURE:
        return "not signed by a key this kernel trusts";
    case Code::MALFORMED:
        return "malformed";
    case Code::WRONG_KIND:
        return "for another kind of program";
    case Code::WRONG_PROGRAM:
        return "another program's file";
    case Code::WRONG_ABI:
        return "built for another version of the user ABI";
    case Code::UNKNOWN_GRANT:
        return "asks for a device or a right this kernel doesn't have";
    case Code::UNKNOWN_ATTRIBUTE:
        return "limits a grant in a way that nothing enforces";
    case Code::GRANT_NOT_ALLOWED:
        return "asks for a device, a channel, a right or more heap than this program may have";
    case Code::OTHER_CHANNEL_SHAPE:
        return "gives a channel another data size than it has";
    case Code::NO_MEMORY:
        return "more than there is memory for";
    }

    return "unknown result";
}

string_view ToString(ProgramKind kind)
{
    switch (kind)
    {
    case ProgramKind::DRIVER:
        return "Driver";
    case ProgramKind::SERVICE:
        return "Service";
    case ProgramKind::APPLICATION:
        return "Application";
    }

    return "Program";
}
