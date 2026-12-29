// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  A driver's file (uapi/driver_record.h), checked: signed by a key this kernel trusts, for the driver expected, asking for
//      nothing beyond what the kernel keeps for it.  Pure, so the host tests compile it.

#include <stdint.h>

#include <bytes>
#include <result>
#include <string_view>

#include "devices/user_device_registry.h"
#include "signed_image.h"
#include "task/channel_registry.h"

typedef enum class DriverFileResultCodes : uint32_t
{
    SUCCESS = 0,

    NOT_SIGNED,
    TOO_OLD,
    BAD_SIGNATURE,          //  or a key that isn't trusted
    MALFORMED,
    WRONG_DRIVER,
    WRONG_ABI,
    UNKNOWN_GRANT,
    GRANT_NOT_ALLOWED,
} DriverFileResultCodes;

struct DriverGrants
{
    DeviceCapabilities devices_ = NO_DEVICE_CAPABILITIES;
    ChannelGrants channels_;
    uint64_t max_heap_ = 0;
    uint32_t system_ = 0;           //  SYSTEM_* rights (uapi/management.h)
};

//  'most_' is the most its record may ask for.

struct ExpectedDriver
{
    minstd::string_view name_;
    uint32_t minimum_version_ = 1;
    DriverGrants most_;
};

struct TrustedKeys
{
    const SigningKey *keys_;
    uint32_t count_;
};

struct DriverFile
{
    uint32_t version_;
    DriverGrants grants_;
    minstd::byte_view image_;
};

using DriverFileResult = minstd::value_result<DriverFileResultCodes, DriverFile>;
using DriverGrantsResult = minstd::value_result<DriverFileResultCodes, DriverGrants>;

//  'file' is read more than once, so nothing untrusted may be able to write it.  The image lies in it.

DriverFileResult OpenDriverFile(minstd::byte_view file, const ExpectedDriver &expected, const TrustedKeys &keys);

//  OpenDriverFile()'s check of the record, without its signature.

DriverGrantsResult CheckDriverRecord(minstd::byte_view record, const ExpectedDriver &expected);

minstd::string_view ToString(DriverFileResultCodes code);
