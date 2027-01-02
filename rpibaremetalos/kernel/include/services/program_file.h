// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The file of a signed program (uapi/program_record.h), checked: signed by a key this kernel trusts, for the program expected, asking for
//      nothing beyond what it may have.  Pure, so the host tests compile it.
//
//  The channels that a record names exist from then on (task/channel_registry.h), if its signature is good.

#include <stdint.h>

#include <bytes>
#include <fixed_string>
#include <result>
#include <string_view>

#include "devices/user_device_registry.h"
#include "signed_image.h"
#include "task/channel_registry.h"
#include "task/grant_table.h"
#include "uapi/program_record.h"

typedef enum class ProgramFileResultCodes : uint32_t
{
    SUCCESS = 0,

    NOT_SIGNED,
    TOO_OLD,
    BAD_SIGNATURE,          //  or a key that isn't trusted
    MALFORMED,
    WRONG_KIND,
    WRONG_PROGRAM,
    WRONG_ABI,
    UNKNOWN_GRANT,
    UNKNOWN_ATTRIBUTE,
    GRANT_NOT_ALLOWED,
    OTHER_CHANNEL_SHAPE,
    NO_MEMORY,
} ProgramFileResultCodes;

typedef enum class ProgramKind : uint32_t
{
    DRIVER = PROGRAM_KIND_DRIVER,
    SERVICE = PROGRAM_KIND_SERVICE,
    APPLICATION = PROGRAM_KIND_APPLICATION,
} ProgramKind;

struct ProgramGrants
{
    GrantTable table_;
    uint64_t max_heap_ = 0;
    minstd::byte_view entries_;             //  the record's, which the table was made from: well formed, and in the record's bytes
    bool at_boot_ = false;
    bool background_ = false;
};

//  A channel that isn't the system's may be called by any signed program.

struct ProgramLimits
{
    UserDeviceSet devices_;
    ChannelSet serves_;
    ChannelSet calls_;                      //  of the system's
    uint64_t max_heap_ = 0;
    SystemGroups system_;
    bool serves_any_other_ = false;         //  any channel that isn't the system's, whatever 'serves_' has
};

//  The most that a driver or service may ask for which the kernel knows from its file only.  What is another program's, it may not have either: that is
//      for RegisterProgram() to say (services/program_manager.h).

ProgramLimits LimitsOfKind(ProgramKind kind);

//  'most_' is the most its record may ask for.

struct ExpectedProgram
{
    minstd::string_view name_;
    ProgramKind kind_ = ProgramKind::DRIVER;
    uint32_t minimum_version_ = 1;
    ProgramLimits most_;
};

struct TrustedKeys
{
    const SigningKey *keys_;
    uint32_t count_;
};

struct ProgramFile
{
    uint32_t version_;
    ProgramGrants grants_;
    minstd::byte_view image_;
};

using ProgramFileResult = minstd::value_result<ProgramFileResultCodes, ProgramFile>;
using ProgramGrantsResult = minstd::value_result<ProgramFileResultCodes, ProgramGrants>;

//  'file' is read more than once, so nothing untrusted may be able to write it.  The image lies in it.

ProgramFileResult OpenProgramFile(minstd::byte_view file, const ExpectedProgram &expected, const TrustedKeys &keys);

//  OpenProgramFile()'s check of the record, without its signature.

ProgramGrantsResult CheckProgramRecord(minstd::byte_view record, const ExpectedProgram &expected);

//  A file whose program isn't known yet, and what its record calls it.  The name lies in the file.

struct NewProgramFile
{
    minstd::string_view name_;
    ProgramKind kind_;
    ProgramFile file_;
};

using NewProgramFileResult = minstd::value_result<ProgramFileResultCodes, NewProgramFile>;

NewProgramFileResult OpenNewProgramFile(minstd::byte_view file, ProgramKind kind, const TrustedKeys &keys);

//  What the line of a record that serves 'channel' says of it.

ChannelShape ShapeByServer(minstd::byte_view entries, minstd::string_view channel);

//  The name of the program's file, without its folder: "test_echo.drv" for the driver test-echo.

using program_file_name = minstd::fixed_string<PROGRAM_NAME_LENGTH + 4>;

program_file_name FileNameOf(minstd::string_view program, ProgramKind kind);

minstd::string_view ToString(ProgramFileResultCodes code);

//  "Driver", "Service" or "Application", as a line of the log begins.

minstd::string_view ToString(ProgramKind kind);
