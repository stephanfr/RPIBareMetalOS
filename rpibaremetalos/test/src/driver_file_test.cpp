// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/driver_file.h"

#include <string.h>

#include "uapi/driver_record.h"
#include "uapi/management.h"
#include "uapi/user_devices.h"

#include "driver_file_fixture.h" //  the sd-card driver's record, version 1, and a 100-byte image, signed with the test key
#include "signing_keys.h"

namespace
{
    using minstd::byte_view;

    constexpr TrustedKeys KEYS = {.keys_ = SIGNING_KEYS, .count_ = SIGNING_KEY_COUNT};

    constexpr ExpectedDriver SD_CARD = {.name_ = "sd-card",
                                        .most_ = {.devices_ = CapabilityFor(UserDeviceId::SD_CARD),
                                                  .channels_ = {.serves_ = CapabilityFor(ChannelId::SD_CARD)}}};

    void CheckCode(DriverFileResultCodes expected, DriverFileResultCodes actual)
    {
        STRCMP_EQUAL(ToString(expected).data(), ToString(actual).data());
    }

    template <typename Result>
    DriverFileResultCodes CodeOf(const Result &result)
    {
        return result ? DriverFileResultCodes::SUCCESS : result.error();
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(DriverFileTests)
    {
        uint8_t file[sizeof(DRIVER_FILE_FIXTURE)] = {};
        ExpectedDriver expected = SD_CARD;

        void setup() override
        {
            memcpy(file, DRIVER_FILE_FIXTURE, sizeof(file));
        }

        void CheckOpen(DriverFileResultCodes code, size_t length = sizeof(DRIVER_FILE_FIXTURE), const TrustedKeys &keys = KEYS)
        {
            CheckCode(code, CodeOf(OpenDriverFile(byte_view(file, length), expected, keys)));
        }
    };

    TEST_GROUP(DriverRecordTests)
    {
        DriverRecord record = {};
        ExpectedDriver expected = {.name_ = "net",
                                   .most_ = {.devices_ = CapabilityFor(UserDeviceId::HW_RNG) | CapabilityFor(UserDeviceId::USB),
                                             .channels_ = {.serves_ = CapabilityFor(ChannelId::TEST_ECHO),
                                                           .calls_ = CapabilityFor(ChannelId::WIFI) | CapabilityFor(ChannelId::HW_RNG)},
                                             .max_heap_ = 0x10000,
                                             .system_ = SYSTEM_CONSOLE_INPUT}};

        void setup() override
        {
            record.magic_ = DRIVER_RECORD_MAGIC;
            record.version_ = 1;
            record.abi_version_ = USER_ABI_VERSION;
            Set(record.name_, "net");
        }

        static void Set(char (&field)[DRIVER_NAME_LENGTH], minstd::string_view name)
        {
            memset(field, 0, sizeof(field));
            memcpy(field, name.data(), name.length());
        }

        DriverGrantsResult Check()
        {
            return CheckDriverRecord(byte_view(reinterpret_cast<const uint8_t *>(&record), sizeof(record)), expected);
        }

        void CheckRefused(DriverFileResultCodes code)
        {
            CheckCode(code, CodeOf(Check()));
        }
    };
#pragma GCC diagnostic pop

    TEST(DriverFileTests, ABuiltAndSignedFileGivesItsGrantsAndImage)
    {
        const DriverFileResult opened = OpenDriverFile(byte_view(file), expected, KEYS);

        CheckCode(DriverFileResultCodes::SUCCESS, CodeOf(opened));
        CHECK_EQUAL(byte_view(file).le32(DRIVER_FILE_RECORD_OFFSET + offsetof(DriverRecord, version_)), opened->version_);
        CHECK_EQUAL(CapabilityFor(UserDeviceId::SD_CARD), opened->grants_.devices_);
        CHECK_EQUAL(CapabilityFor(ChannelId::SD_CARD), opened->grants_.channels_.serves_);
        CHECK_EQUAL(NO_CHANNEL_CAPABILITIES, opened->grants_.channels_.calls_);
        CHECK_EQUAL(100u, opened->image_.length());
        POINTERS_EQUAL(file + DRIVER_FILE_IMAGE_OFFSET, opened->image_.data());
    }

    TEST(DriverFileTests, AChangeToTheRecordOrTheImageIsRefused)
    {
        for (const size_t offset : {size_t{DRIVER_FILE_RECORD_OFFSET + 16}, size_t{DRIVER_FILE_IMAGE_OFFSET - 1}, sizeof(file) - 1})
        {
            file[offset] ^= 1;
            CheckOpen(DriverFileResultCodes::BAD_SIGNATURE);
            file[offset] ^= 1;
        }

        CheckOpen(DriverFileResultCodes::SUCCESS);
    }

    TEST(DriverFileTests, AGenuineFileIsRefusedForAnotherDriver)
    {
        expected.name_ = "console";
        CheckOpen(DriverFileResultCodes::WRONG_DRIVER);

        expected.name_ = "sd-car";
        CheckOpen(DriverFileResultCodes::WRONG_DRIVER);
    }

    TEST(DriverFileTests, AnUntrustedKeyAnOldVersionAndACutFileAreRefused)
    {
        CheckOpen(DriverFileResultCodes::BAD_SIGNATURE, sizeof(file), {.keys_ = SIGNING_KEYS, .count_ = 0});
        CheckOpen(DriverFileResultCodes::NOT_SIGNED, sizeof(file) - 1);
        CheckOpen(DriverFileResultCodes::NOT_SIGNED, 0);

        expected.minimum_version_ = OpenDriverFile(byte_view(file), expected, KEYS)->version_ + 1;
        CheckOpen(DriverFileResultCodes::TOO_OLD);
    }

    TEST(DriverRecordTests, NamesBecomeCapabilitiesInAnyPosition)
    {
        Set(record.devices_[0], DEVICE_NAME_IPROC_RNG200);
        Set(record.devices_[1], DEVICE_NAME_BCM2835_RNG);
        Set(record.devices_[3], DEVICE_NAME_USB);
        Set(record.calls_[DRIVER_RECORD_MAX_CALLS - 1], CHANNEL_NAME_WIFI);

        const DriverGrantsResult grants = Check();

        CheckCode(DriverFileResultCodes::SUCCESS, CodeOf(grants));
        CHECK_EQUAL(CapabilityFor(UserDeviceId::HW_RNG) | CapabilityFor(UserDeviceId::USB), grants->devices_);
        CHECK_EQUAL(NO_CHANNEL_CAPABILITIES, grants->channels_.serves_);
        CHECK_EQUAL(CapabilityFor(ChannelId::WIFI), grants->channels_.calls_);
    }

    TEST(DriverRecordTests, AGrantBeyondTheDriversMostIsRefused)
    {
        Set(record.devices_[0], DEVICE_NAME_SD_CARD);
        CheckRefused(DriverFileResultCodes::GRANT_NOT_ALLOWED);

        Set(record.devices_[0], "");
        Set(record.serves_[0], CHANNEL_NAME_WIFI);
        CheckRefused(DriverFileResultCodes::GRANT_NOT_ALLOWED);

        Set(record.serves_[0], "");
        Set(record.calls_[0], CHANNEL_NAME_TEST_ECHO);
        CheckRefused(DriverFileResultCodes::GRANT_NOT_ALLOWED);
    }

    TEST(DriverRecordTests, AHeapUpToTheDriversMostInWholePagesIsGranted)
    {
        CHECK_EQUAL(0u, Check()->max_heap_);

        for (const uint64_t size : {uint64_t{0x1000}, uint64_t{0x10000}})
        {
            record.max_heap_ = size;
            CHECK_EQUAL(size, Check()->max_heap_);
        }

        for (const uint64_t size : {uint64_t{0x11000}, uint64_t{0x100000000}, uint64_t{0xFFFFFFFFFFFFF000}})
        {
            record.max_heap_ = size;
            CheckRefused(DriverFileResultCodes::GRANT_NOT_ALLOWED);
        }

        record.max_heap_ = 0x1001;
        CheckRefused(DriverFileResultCodes::MALFORMED);
    }

    TEST(DriverRecordTests, OnlyTheDriversOwnSystemRightsAreGranted)
    {
        CHECK_EQUAL(0u, Check()->system_);

        record.system_ = SYSTEM_CONSOLE_INPUT;
        CHECK_EQUAL(static_cast<uint32_t>(SYSTEM_CONSOLE_INPUT), Check()->system_);

        for (const uint32_t rights : {SYSTEM_CONTROL, SYSTEM_CONTROL | SYSTEM_CONSOLE_INPUT})
        {
            record.system_ = rights;
            CheckRefused(DriverFileResultCodes::GRANT_NOT_ALLOWED);
        }

        record.system_ = SYSTEM_RIGHTS + 1;
        CheckRefused(DriverFileResultCodes::UNKNOWN_GRANT);
    }

    TEST(DriverRecordTests, AnUnknownDeviceOrChannelIsRefused)
    {
        Set(record.devices_[0], "toaster");
        CheckRefused(DriverFileResultCodes::UNKNOWN_GRANT);

        Set(record.devices_[0], "");
        Set(record.calls_[0], "wif");
        CheckRefused(DriverFileResultCodes::UNKNOWN_GRANT);
    }

    TEST(DriverRecordTests, ANameWithoutItsEndOrWithBytesAfterItIsMalformed)
    {
        memset(record.name_, 'a', sizeof(record.name_));
        CheckRefused(DriverFileResultCodes::MALFORMED);

        Set(record.name_, "net");
        record.name_[DRIVER_NAME_LENGTH - 1] = 'x';
        CheckRefused(DriverFileResultCodes::MALFORMED);
    }

    TEST(DriverRecordTests, AnotherAbiOrAFieldThisKernelDoesntKnowIsRefused)
    {
        record.abi_version_ = USER_ABI_VERSION + 1;
        CheckRefused(DriverFileResultCodes::WRONG_ABI);

        record.abi_version_ = USER_ABI_VERSION;
        record.reserved_fields_[sizeof(record.reserved_fields_) - 1] = 1;
        CheckRefused(DriverFileResultCodes::MALFORMED);

        record.reserved_fields_[sizeof(record.reserved_fields_) - 1] = 0;
        record.state_layout_ = 1;
        CHECK_TRUE(Check().has_value());

        record.reserved_ = 1;
        CheckRefused(DriverFileResultCodes::MALFORMED);

        record.reserved_ = 0;
        record.magic_ = 0;
        CheckRefused(DriverFileResultCodes::MALFORMED);
    }

    TEST(DriverRecordTests, EveryChannelIsFoundByItsName)
    {
        for (uint32_t id = 0; id < static_cast<uint32_t>(ChannelId::COUNT); id++)
        {
            const minstd::string_view name = ChannelName(static_cast<ChannelId>(id));

            CHECK_FALSE(name.empty());
            CHECK_TRUE(FindChannel(name).has_value());
            CHECK_EQUAL(id, static_cast<uint32_t>(*FindChannel(name)));
        }
    }
} // namespace
