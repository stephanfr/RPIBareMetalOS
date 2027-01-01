// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/program_file.h"

#include <string.h>

#include "uapi/management.h"
#include "uapi/program_record.h"
#include "uapi/user_devices.h"

#include "program_file_fixture.h" //  the sd-card driver's record, version 1, and a 100-byte image, signed with the test key
#include "signing_keys.h"

namespace
{
    using minstd::byte_view;

    constexpr TrustedKeys KEYS = {.keys_ = SIGNING_KEYS, .count_ = SIGNING_KEY_COUNT};

    constexpr ExpectedProgram SD_CARD = {.name_ = "sd-card",
                                         .most_ = {.devices_ = CapabilityFor(UserDeviceId::SD_CARD),
                                                   .channels_ = {.serves_ = CapabilityFor(ChannelId::SD_CARD)}}};

    void CheckCode(ProgramFileResultCodes expected, ProgramFileResultCodes actual)
    {
        STRCMP_EQUAL(ToString(expected).data(), ToString(actual).data());
    }

    template <typename Result>
    ProgramFileResultCodes CodeOf(const Result &result)
    {
        return result ? ProgramFileResultCodes::SUCCESS : result.error();
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ProgramFileTests)
    {
        uint8_t file[sizeof(PROGRAM_FILE_FIXTURE)] = {};
        ExpectedProgram expected = SD_CARD;

        void setup() override
        {
            memcpy(file, PROGRAM_FILE_FIXTURE, sizeof(file));
        }

        void CheckOpen(ProgramFileResultCodes code, size_t length = sizeof(PROGRAM_FILE_FIXTURE), const TrustedKeys &keys = KEYS)
        {
            CheckCode(code, CodeOf(OpenProgramFile(byte_view(file, length), expected, keys)));
        }
    };

    TEST_GROUP(ProgramRecordTests)
    {
        ProgramRecord record = {};
        ExpectedProgram expected = {.name_ = "net",
                                    .most_ = {.devices_ = CapabilityFor(UserDeviceId::HW_RNG) | CapabilityFor(UserDeviceId::USB),
                                              .channels_ = {.serves_ = CapabilityFor(ChannelId::TEST_ECHO),
                                                            .calls_ = CapabilityFor(ChannelId::WIFI) | CapabilityFor(ChannelId::HW_RNG)},
                                             .max_heap_ = 0x10000,
                                             .system_ = SYSTEM_CONSOLE_INPUT}};

        void setup() override
        {
            record.magic_ = PROGRAM_RECORD_MAGIC;
            record.kind_ = PROGRAM_KIND_DRIVER;
            record.version_ = 1;
            record.abi_version_ = USER_ABI_VERSION;
            Set(record.name_, "net");
        }

        static void Set(char (&field)[PROGRAM_NAME_LENGTH], minstd::string_view name)
        {
            memset(field, 0, sizeof(field));
            memcpy(field, name.data(), name.length());
        }

        ProgramGrantsResult Check()
        {
            return CheckProgramRecord(byte_view(reinterpret_cast<const uint8_t *>(&record), sizeof(record)), expected);
        }

        void CheckRefused(ProgramFileResultCodes code)
        {
            CheckCode(code, CodeOf(Check()));
        }
    };
#pragma GCC diagnostic pop

    TEST(ProgramFileTests, ABuiltAndSignedFileGivesItsGrantsAndImage)
    {
        const ProgramFileResult opened = OpenProgramFile(byte_view(file), expected, KEYS);

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(opened));
        CHECK_EQUAL(byte_view(file).le32(PROGRAM_FILE_RECORD_OFFSET + offsetof(ProgramRecord, version_)), opened->version_);
        CHECK_EQUAL(CapabilityFor(UserDeviceId::SD_CARD), opened->grants_.devices_);
        CHECK_EQUAL(CapabilityFor(ChannelId::SD_CARD), opened->grants_.channels_.serves_);
        CHECK_EQUAL(NO_CHANNEL_CAPABILITIES, opened->grants_.channels_.calls_);
        CHECK_EQUAL(100u, opened->image_.length());
        POINTERS_EQUAL(file + PROGRAM_FILE_IMAGE_OFFSET, opened->image_.data());
    }

    TEST(ProgramFileTests, AChangeToTheRecordOrTheImageIsRefused)
    {
        for (const size_t offset : {size_t{PROGRAM_FILE_RECORD_OFFSET + 16}, size_t{PROGRAM_FILE_IMAGE_OFFSET - 1}, sizeof(file) - 1})
        {
            file[offset] ^= 1;
            CheckOpen(ProgramFileResultCodes::BAD_SIGNATURE);
            file[offset] ^= 1;
        }

        CheckOpen(ProgramFileResultCodes::SUCCESS);
    }

    TEST(ProgramFileTests, AGenuineFileIsRefusedForAnotherProgram)
    {
        expected.name_ = "console";
        CheckOpen(ProgramFileResultCodes::WRONG_PROGRAM);

        expected.name_ = "sd-car";
        CheckOpen(ProgramFileResultCodes::WRONG_PROGRAM);
    }

    TEST(ProgramFileTests, AGenuineDriversFileIsRefusedForAService)
    {
        expected.kind_ = ProgramKind::SERVICE;
        CheckOpen(ProgramFileResultCodes::WRONG_KIND);
    }

    TEST(ProgramFileTests, AnUntrustedKeyAnOldVersionAndACutFileAreRefused)
    {
        CheckOpen(ProgramFileResultCodes::BAD_SIGNATURE, sizeof(file), {.keys_ = SIGNING_KEYS, .count_ = 0});
        CheckOpen(ProgramFileResultCodes::NOT_SIGNED, sizeof(file) - 1);
        CheckOpen(ProgramFileResultCodes::NOT_SIGNED, 0);

        expected.minimum_version_ = OpenProgramFile(byte_view(file), expected, KEYS)->version_ + 1;
        CheckOpen(ProgramFileResultCodes::TOO_OLD);
    }

    TEST(ProgramRecordTests, ADriversFileIsRefusedForAServiceAndTheReverse)
    {
        for (const uint32_t kind : {PROGRAM_KIND_DRIVER, PROGRAM_KIND_SERVICE})
        {
            record.kind_ = kind;

            for (const ProgramKind wanted : {ProgramKind::DRIVER, ProgramKind::SERVICE})
            {
                expected.kind_ = wanted;
                CheckCode((static_cast<uint32_t>(wanted) == kind) ? ProgramFileResultCodes::SUCCESS : ProgramFileResultCodes::WRONG_KIND, CodeOf(Check()));
            }
        }

        for (const uint32_t kind : {0, PROGRAM_KIND_SERVICE + 1})
        {
            record.kind_ = kind;
            CheckRefused(ProgramFileResultCodes::WRONG_KIND);
        }
    }

    TEST(ProgramRecordTests, NamesBecomeCapabilitiesInAnyPosition)
    {
        Set(record.devices_[0], DEVICE_NAME_IPROC_RNG200);
        Set(record.devices_[1], DEVICE_NAME_BCM2835_RNG);
        Set(record.devices_[3], DEVICE_NAME_USB);
        Set(record.calls_[PROGRAM_RECORD_MAX_CALLS - 1], CHANNEL_NAME_WIFI);

        const ProgramGrantsResult grants = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(grants));
        CHECK_EQUAL(CapabilityFor(UserDeviceId::HW_RNG) | CapabilityFor(UserDeviceId::USB), grants->devices_);
        CHECK_EQUAL(NO_CHANNEL_CAPABILITIES, grants->channels_.serves_);
        CHECK_EQUAL(CapabilityFor(ChannelId::WIFI), grants->channels_.calls_);
    }

    TEST(ProgramRecordTests, AGrantBeyondTheProgramsMostIsRefused)
    {
        Set(record.devices_[0], DEVICE_NAME_SD_CARD);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        Set(record.devices_[0], "");
        Set(record.serves_[0], CHANNEL_NAME_WIFI);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        Set(record.serves_[0], "");
        Set(record.calls_[0], CHANNEL_NAME_TEST_ECHO);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
    }

    TEST(ProgramRecordTests, AHeapUpToTheProgramsMostInWholePagesIsGranted)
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
            CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
        }

        record.max_heap_ = 0x1001;
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, OnlyTheProgramsOwnSystemRightsAreGranted)
    {
        CHECK_EQUAL(0u, Check()->system_);

        record.system_ = SYSTEM_CONSOLE_INPUT;
        CHECK_EQUAL(static_cast<uint32_t>(SYSTEM_CONSOLE_INPUT), Check()->system_);

        for (const uint32_t rights : {SYSTEM_CONTROL, SYSTEM_CONTROL | SYSTEM_CONSOLE_INPUT})
        {
            record.system_ = rights;
            CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
        }

        record.system_ = SYSTEM_RIGHTS + 1;
        CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);
    }

    TEST(ProgramRecordTests, AnUnknownDeviceOrChannelIsRefused)
    {
        Set(record.devices_[0], "toaster");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);

        Set(record.devices_[0], "");
        Set(record.calls_[0], "wif");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);
    }

    TEST(ProgramRecordTests, ANameWithoutItsEndOrWithBytesAfterItIsMalformed)
    {
        memset(record.name_, 'a', sizeof(record.name_));
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        Set(record.name_, "net");
        record.name_[PROGRAM_NAME_LENGTH - 1] = 'x';
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, AnotherAbiOrAFieldThisKernelDoesntKnowIsRefused)
    {
        record.abi_version_ = USER_ABI_VERSION + 1;
        CheckRefused(ProgramFileResultCodes::WRONG_ABI);

        record.abi_version_ = USER_ABI_VERSION;
        record.reserved_fields_[sizeof(record.reserved_fields_) - 1] = 1;
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        record.reserved_fields_[sizeof(record.reserved_fields_) - 1] = 0;
        record.state_layout_ = 1;
        CHECK_TRUE(Check().has_value());

        record.magic_ = 0;
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, EveryChannelIsFoundByItsName)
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
