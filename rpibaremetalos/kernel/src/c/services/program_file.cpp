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
        default:
            return false;
        }
    }

    //  The kernel's own attributes go into 'grant'.  A channel's others are for its server, which isn't known here: see ChannelScopes.

    Code ReadAttributes(const RecordEntry &entry, ChannelGrant &grant)
    {
        bool understands = false;
        bool servers = false;

        for (AttributeReader reader(entry.attributes_); !reader.Done();)
        {
            const AttributeReader::Result attribute = reader.Next();

            if (!attribute)
            {
                return Code::MALFORMED;
            }

            if ((entry.type_ == PROGRAM_ENTRY_SERVE) && (attribute->name_ == string_view(PROGRAM_ATTRIBUTE_UNDERSTANDS)))
            {
                if (understands || (attribute->value_type_ != PROGRAM_VALUE_TEXT) || !IsListOfAttributes(attribute->text_))
                {
                    return Code::MALFORMED;
                }

                understands = true;
                continue;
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

    //  What the entry asks for, added to 'table'.

    Code AddGrant(GrantTable &table, const RecordEntry &entry, ProgramKind kind)
    {
        minstd::optional<UserDeviceId> device;
        minstd::optional<ChannelId> channel;
        minstd::optional<SystemGroup> group;

        switch (entry.type_)
        {
        case PROGRAM_ENTRY_DEVICE:
            device = FindUserDeviceId(entry.name_);
            break;
        case PROGRAM_ENTRY_SERVE:
        case PROGRAM_ENTRY_CHANNEL:
            channel = FindChannel(entry.name_);
            break;
        case PROGRAM_ENTRY_SYSTEM:
            group = FindSystemGroup(entry.name_);
            break;
        }

        if (!device && !channel && !group)
        {
            return Code::UNKNOWN_GRANT;
        }

        if (!KindMayHave(kind, entry.type_))
        {
            return Code::GRANT_NOT_ALLOWED;
        }

        ChannelGrant grant = {.channel_ = channel ? *channel : ChannelId::COUNT, .serves_ = (entry.type_ == PROGRAM_ENTRY_SERVE)};

        if (const Code read = ReadAttributes(entry, grant); read != Code::SUCCESS)
        {
            return read;
        }

        if (group)
        {
            table.Add(*group);
            return Code::SUCCESS;
        }

        return (device ? table.Add(*device) : table.Add(grant)) ? Code::SUCCESS : Code::GRANT_NOT_ALLOWED;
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

            if (const Code added = AddGrant(grants.table_, *entry, kind); added != Code::SUCCESS)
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

        return most.serves_.Contains(asked.Served()) && most.calls_.Contains(asked.Called()) && most.system_.Contains(asked.System());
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
} // namespace

ProgramFileResult OpenProgramFile(byte_view file, const ExpectedProgram &expected, const TrustedKeys &keys)
{
    const SignedImagePolicy policy = {.type = SIGNED_IMAGE_TYPE_PROGRAM,
                                      .header_offset = 0,
                                      .minimum_version = expected.minimum_version_,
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

    const ProgramGrantsResult grants = CheckProgramRecord(file.subview(PROGRAM_FILE_RECORD_OFFSET, sizeof(ProgramRecord)), expected);

    if (!grants)
    {
        return minstd::unexpected(grants.error());
    }

    return ProgramFile{.version_ = info.image_version, .grants_ = *grants, .image_ = file.first(info.length).subview(PROGRAM_FILE_IMAGE_OFFSET)};
}

ProgramGrantsResult CheckProgramRecord(byte_view record, const ExpectedProgram &expected)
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

    if (record.le32(offsetof(ProgramRecord, kind_)) != static_cast<uint32_t>(expected.kind_))
    {
        return minstd::unexpected(Code::WRONG_KIND);
    }

    const RecordNameResult name = RecordName(record.subview(offsetof(ProgramRecord, name_), PROGRAM_NAME_LENGTH));

    if (!name)
    {
        return minstd::unexpected(Code::MALFORMED);
    }

    if (*name != expected.name_)
    {
        return minstd::unexpected(Code::WRONG_PROGRAM);
    }

    const ProgramGrantsResult asked = GrantsOf(entries.first(entries_size), expected.kind_);

    if (!asked)
    {
        return asked;
    }

    ProgramGrants grants = *asked;
    const ProgramLimits &most = expected.most_;

    grants.entries_ = entries.first(entries_size);
    grants.max_heap_ = record.le64(offsetof(ProgramRecord, max_heap_));

    if ((grants.max_heap_ % HEAP_PAGE) != 0)
    {
        return minstd::unexpected(Code::MALFORMED);
    }

    if (((expected.kind_ == ProgramKind::DRIVER) && (grants.max_heap_ != 0)) || (grants.max_heap_ > most.max_heap_) ||
        !Within(grants.table_, most))
    {
        return minstd::unexpected(Code::GRANT_NOT_ALLOWED);
    }

    return grants;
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
        return "asks for a device, a channel or a right this kernel doesn't have";
    case Code::UNKNOWN_ATTRIBUTE:
        return "limits a grant in a way that nothing enforces";
    case Code::GRANT_NOT_ALLOWED:
        return "asks for a device, a channel, a right or more heap than this program may have";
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
