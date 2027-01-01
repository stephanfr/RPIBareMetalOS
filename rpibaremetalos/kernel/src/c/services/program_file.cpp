// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/program_file.h"

#include <stddef.h>

#include "services/record_entries.h"
#include "uapi/management.h"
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

    minstd::optional<uint32_t> FindSystemRight(string_view name)
    {
        struct Right
        {
            string_view name_;
            uint32_t right_;
        };

        constexpr Right RIGHTS[] = {{.name_ = SYSTEM_NAME_CONTROL, .right_ = SYSTEM_CONTROL},
                                    {.name_ = SYSTEM_NAME_CONSOLE_INPUT, .right_ = SYSTEM_CONSOLE_INPUT},
                                    {.name_ = SYSTEM_NAME_INSPECT, .right_ = SYSTEM_INSPECT}};

        static_assert((RIGHTS[0].right_ | RIGHTS[1].right_ | RIGHTS[2].right_) == SYSTEM_RIGHTS, "a name for every right");

        for (const Right &right : RIGHTS)
        {
            if (right.name_ == name)
            {
                return right.right_;
            }
        }

        return {};
    }

    //  Adds to 'set' the capability that 'id' stands for, if the kernel found one.

    template <typename Id>
    bool Add(uint32_t &set, const minstd::optional<Id> &id)
    {
        if (!id)
        {
            return false;
        }

        set |= CapabilityFor(*id);

        return true;
    }

    //  Of the grants, what the entries give.  No channel's server enforces an attribute yet, so one that has any is refused.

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

            bool known = false;

            switch (entry->type_)
            {
            case PROGRAM_ENTRY_DEVICE:
                known = Add(grants.devices_, FindUserDeviceId(entry->name_));
                break;
            case PROGRAM_ENTRY_SERVE:
                known = Add(grants.channels_.serves_, FindChannel(entry->name_));
                break;
            case PROGRAM_ENTRY_CHANNEL:
                known = Add(grants.channels_.calls_, FindChannel(entry->name_));
                break;
            case PROGRAM_ENTRY_SYSTEM:
                if (const minstd::optional<uint32_t> right = FindSystemRight(entry->name_))
                {
                    grants.system_ |= *right;
                    known = true;
                }
                break;
            }

            if (!known)
            {
                return minstd::unexpected(Code::UNKNOWN_GRANT);
            }

            if (!KindMayHave(kind, entry->type_))
            {
                return minstd::unexpected(Code::GRANT_NOT_ALLOWED);
            }

            if (!entry->attributes_.empty())
            {
                return minstd::unexpected(Code::UNKNOWN_ATTRIBUTE);
            }
        }

        return grants;
    }

    constexpr bool Within(uint32_t asked, uint32_t most)
    {
        return (asked & ~most) == 0;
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
    const ProgramGrants &most = expected.most_;

    grants.max_heap_ = record.le64(offsetof(ProgramRecord, max_heap_));

    if ((grants.max_heap_ % HEAP_PAGE) != 0)
    {
        return minstd::unexpected(Code::MALFORMED);
    }

    if (((expected.kind_ == ProgramKind::DRIVER) && (grants.max_heap_ != 0)) || (grants.max_heap_ > most.max_heap_) || !Within(grants.system_, most.system_) ||
        !Within(grants.devices_, most.devices_) || !Within(grants.channels_.serves_, most.channels_.serves_) || !Within(grants.channels_.calls_, most.channels_.calls_))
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
        return "limits a grant in a way this kernel doesn't enforce";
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
