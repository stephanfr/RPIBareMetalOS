// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/program_file.h"

#include <stddef.h>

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

    using NameResult = minstd::value_result<Code, string_view>;

    //  A name ends in a NUL, with nothing after it.

    NameResult NameAt(byte_view record, size_t offset)
    {
        const byte_view field = record.subview(offset, PROGRAM_NAME_LENGTH);
        size_t length = 0;

        while ((length < field.length()) && (field[length] != 0))
        {
            length++;
        }

        if ((length >= PROGRAM_NAME_LENGTH) || !AllZero(field.subview(length)))
        {
            return minstd::unexpected(Code::MALFORMED);
        }

        return string_view(reinterpret_cast<const char *>(field.data()), length);
    }

    using CapabilitiesResult = minstd::value_result<Code, uint32_t>;

    //  The capabilities for a table of names, each found by 'find'.

    template <typename Find>
    CapabilitiesResult Named(byte_view record, size_t offset, uint32_t count, Find find)
    {
        uint32_t capabilities = 0;

        for (uint32_t i = 0; i < count; i++)
        {
            const NameResult name = NameAt(record, offset + i * PROGRAM_NAME_LENGTH);

            if (!name)
            {
                return minstd::unexpected(name.error());
            }

            if (name->empty())
            {
                continue;
            }

            const auto id = find(*name);

            if (!id)
            {
                return minstd::unexpected(Code::UNKNOWN_GRANT);
            }

            capabilities |= CapabilityFor(*id);
        }

        return capabilities;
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

    if (!AllZero(record.subview(offsetof(ProgramRecord, reserved_fields_))))
    {
        return minstd::unexpected(Code::MALFORMED);
    }

    if (record.le32(offsetof(ProgramRecord, kind_)) != static_cast<uint32_t>(expected.kind_))
    {
        return minstd::unexpected(Code::WRONG_KIND);
    }

    const NameResult name = NameAt(record, offsetof(ProgramRecord, name_));

    if (!name)
    {
        return minstd::unexpected(name.error());
    }

    if (*name != expected.name_)
    {
        return minstd::unexpected(Code::WRONG_PROGRAM);
    }

    const CapabilitiesResult devices = Named(record, offsetof(ProgramRecord, devices_), PROGRAM_RECORD_MAX_DEVICES, FindUserDeviceId);
    const CapabilitiesResult serves = Named(record, offsetof(ProgramRecord, serves_), PROGRAM_RECORD_MAX_SERVES, FindChannel);
    const CapabilitiesResult calls = Named(record, offsetof(ProgramRecord, calls_), PROGRAM_RECORD_MAX_CALLS, FindChannel);

    for (const CapabilitiesResult *table : {&devices, &serves, &calls})
    {
        if (!*table)
        {
            return minstd::unexpected(table->error());
        }
    }

    const byte_view heap = record.subview(offsetof(ProgramRecord, max_heap_), sizeof(uint64_t));
    const uint64_t max_heap = heap.le32(0) | (static_cast<uint64_t>(heap.le32(4)) << 32);

    if ((max_heap % HEAP_PAGE) != 0)
    {
        return minstd::unexpected(Code::MALFORMED);
    }

    const uint32_t system = record.le32(offsetof(ProgramRecord, system_));

    if (!Within(system, SYSTEM_RIGHTS))
    {
        return minstd::unexpected(Code::UNKNOWN_GRANT);
    }

    if ((max_heap > expected.most_.max_heap_) || !Within(system, expected.most_.system_) || !Within(*devices, expected.most_.devices_) || !Within(*serves, expected.most_.channels_.serves_) || !Within(*calls, expected.most_.channels_.calls_))
    {
        return minstd::unexpected(Code::GRANT_NOT_ALLOWED);
    }

    return ProgramGrants{.devices_ = *devices, .channels_ = {.serves_ = *serves, .calls_ = *calls}, .max_heap_ = max_heap, .system_ = system};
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
        return "a driver's where a service's belongs, or a service's where a driver's does";
    case Code::WRONG_PROGRAM:
        return "another program's file";
    case Code::WRONG_ABI:
        return "built for another version of the user ABI";
    case Code::UNKNOWN_GRANT:
        return "asks for a device, a channel or a right this kernel doesn't have";
    case Code::GRANT_NOT_ALLOWED:
        return "asks for a device, a channel, a right or more heap than this program may have";
    }

    return "unknown result";
}

string_view ToString(ProgramKind kind)
{
    return (kind == ProgramKind::SERVICE) ? minstd::string_view("Service") : minstd::string_view("Driver");
}
