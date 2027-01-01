// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/program_file.h"

#include <stddef.h>
#include <string.h>

#include "uapi/management.h"
#include "uapi/program_record.h"
#include "uapi/user_devices.h"

#include "program_file_fixture.h" //  the sd-card driver's record, version 1, and a 100-byte image, signed with the test key
#include "record_builder.h"
#include "signing_keys.h"

namespace
{
    using minstd::byte_view;

    constexpr TrustedKeys KEYS = {.keys_ = SIGNING_KEYS, .count_ = SIGNING_KEY_COUNT};

    constexpr ExpectedProgram SD_CARD = {.name_ = "sd-card",
                                         .most_ = {.devices_ = CapabilityFor(UserDeviceId::SD_CARD),
                                                   .channels_ = {.serves_ = CapabilityFor(ChannelId::SD_CARD)}}};

    constexpr ExpectedProgram NET = {.name_ = "net",
                                     .most_ = {.devices_ = CapabilityFor(UserDeviceId::HW_RNG) | CapabilityFor(UserDeviceId::USB),
                                               .channels_ = {.serves_ = CapabilityFor(ChannelId::TEST_ECHO),
                                                             .calls_ = CapabilityFor(ChannelId::WIFI) | CapabilityFor(ChannelId::HW_RNG)},
                                               .max_heap_ = 0x10000,
                                               .system_ = SYSTEM_CONSOLE_INPUT}};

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
        RecordBuilder builder;
        ExpectedProgram expected = NET;

        void AllowEverything()
        {
            expected.most_ = {.devices_ = UINT32_MAX, .channels_ = {.serves_ = UINT32_MAX, .calls_ = UINT32_MAX}, .max_heap_ = UINT64_MAX, .system_ = UINT32_MAX};
        }

        ProgramGrantsResult Check()
        {
            return CheckProgramRecord(builder.RecordBytes(), expected);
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

    TEST(ProgramFileTests, AGoodSignatureDoesNotMakeUpForABadRecordOrNoImage)
    {
        CheckCode(ProgramFileResultCodes::MALFORMED, CodeOf(OpenProgramFile(byte_view(SIGNED_BAD_RECORD_FIXTURE), expected, KEYS)));
        CheckCode(ProgramFileResultCodes::MALFORMED, CodeOf(OpenProgramFile(byte_view(SIGNED_WITHOUT_IMAGE_FIXTURE), expected, KEYS)));
    }

    TEST(ProgramRecordTests, EachKindIsAcceptedOnlyWhereItIsExpected)
    {
        for (const uint32_t kind : {uint32_t{PROGRAM_KIND_DRIVER}, uint32_t{PROGRAM_KIND_SERVICE}, uint32_t{PROGRAM_KIND_APPLICATION}})
        {
            builder.Record().kind_ = kind;

            for (const ProgramKind wanted : {ProgramKind::DRIVER, ProgramKind::SERVICE, ProgramKind::APPLICATION})
            {
                expected.kind_ = wanted;

                CheckCode((static_cast<uint32_t>(wanted) == kind) ? ProgramFileResultCodes::SUCCESS : ProgramFileResultCodes::WRONG_KIND, CodeOf(Check()));
            }
        }

        for (const uint32_t kind : {uint32_t{0}, uint32_t{PROGRAM_KIND_APPLICATION + 1}})
        {
            builder.Record().kind_ = kind;
            CheckRefused(ProgramFileResultCodes::WRONG_KIND);
        }
    }

    TEST(ProgramRecordTests, NamesBecomeCapabilitiesInAnyPosition)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_IPROC_RNG200);
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_BCM2835_RNG);
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_TEST_ECHO);
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);

        const ProgramGrantsResult grants = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(grants));
        CHECK_EQUAL(CapabilityFor(UserDeviceId::HW_RNG) | CapabilityFor(UserDeviceId::USB), grants->devices_);
        CHECK_EQUAL(CapabilityFor(ChannelId::TEST_ECHO), grants->channels_.serves_);
        CHECK_EQUAL(CapabilityFor(ChannelId::WIFI), grants->channels_.calls_);
    }

    TEST(ProgramRecordTests, AGrantOfAnotherKindsIsRefused)
    {
        AllowEverything();

        expected.kind_ = ProgramKind::SERVICE;
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;

        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        expected.kind_ = ProgramKind::APPLICATION;
        builder.Record().kind_ = PROGRAM_KIND_APPLICATION;

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        expected.kind_ = ProgramKind::DRIVER;
        builder.Record().kind_ = PROGRAM_KIND_DRIVER;

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Record().max_heap_ = 0x1000;
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
    }

    TEST(ProgramRecordTests, EveryKindMayCallAChannel)
    {
        AllowEverything();

        for (const ProgramKind kind : {ProgramKind::DRIVER, ProgramKind::SERVICE, ProgramKind::APPLICATION})
        {
            expected.kind_ = kind;
            builder.Record().kind_ = static_cast<uint32_t>(kind);
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);

            CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));
        }
    }

    TEST(ProgramRecordTests, AGrantBeyondTheProgramsMostIsRefused)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_SD_CARD);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, ChannelName(ChannelId::TEST_ECHO));
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;
        expected.kind_ = ProgramKind::SERVICE;
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_CONTROL);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
    }

    TEST(ProgramRecordTests, AHeapUpToTheProgramsMostInWholePagesIsGranted)
    {
        expected.kind_ = ProgramKind::SERVICE;
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;

        CHECK_EQUAL(0u, Check()->max_heap_);

        for (const uint64_t size : {uint64_t{0x1000}, uint64_t{0x10000}})
        {
            builder.Record().max_heap_ = size;
            CHECK_EQUAL(size, Check()->max_heap_);
        }

        for (const uint64_t size : {uint64_t{0x11000}, uint64_t{0x100000000}, uint64_t{0xFFFFFFFFFFFFF000}})
        {
            builder.Record().max_heap_ = size;
            CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
        }

        builder.Record().max_heap_ = 0x1001;
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, EachSystemNameGivesExactlyItsOwnRight)
    {
        expected.kind_ = ProgramKind::SERVICE;
        expected.most_.system_ = SYSTEM_RIGHTS;
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;

        CHECK_EQUAL(0u, Check()->system_);

        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_CONTROL);
        CHECK_EQUAL(SYSTEM_CONTROL, Check()->system_);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_CONSOLE_INPUT);
        CHECK_EQUAL(SYSTEM_CONSOLE_INPUT, Check()->system_);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);
        CHECK_EQUAL(SYSTEM_INSPECT, Check()->system_);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_CONTROL);
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);
        CHECK_EQUAL(SYSTEM_CONTROL | SYSTEM_INSPECT, Check()->system_);
    }

    TEST(ProgramRecordTests, AnUnknownSystemNameIsNotAGrant)
    {
        expected.kind_ = ProgramKind::SERVICE;
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;

        for (const minstd::string_view name : {minstd::string_view("Control"), minstd::string_view("controls"), minstd::string_view("power")})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_SYSTEM, name);
            CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);
        }

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, ""); //  an entry without a name is malformed before its type is read
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, AnUnknownDeviceOrChannelNameIsRefused)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, "toaster");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, "wif");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);
    }

    TEST(ProgramRecordTests, AnEntryOfTypeTheKernelDoesntKnowIsRefused)
    {
        for (const uint32_t type : {uint32_t{0}, uint32_t{5}, uint32_t{0xFFFF}})
        {
            builder.Clear();
            builder.Entry(type, DEVICE_NAME_USB);
            CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);
        }
    }

    TEST(ProgramRecordTests, AnEntryWithAnAttributeIsRefused)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("plain");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("count", 4);
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("text", "one");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        builder.Attribute("plain");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("count", 4);
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;
        expected.kind_ = ProgramKind::SERVICE;
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);
        builder.Attribute("text", "one");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);
    }

    TEST(ProgramRecordTests, TheMostEntriesAreGrantedAndOneMoreIsMalformed)
    {
        for (uint32_t i = 0; i < PROGRAM_RECORD_MAX_ENTRIES; i++)
        {
            builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        }

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, EntriesSizeBeyondTheEntriesIsMalformed)
    {
        for (const uint32_t size : {uint32_t{PROGRAM_RECORD_ENTRIES_SIZE + 1}, uint32_t{0xFFFFFFFF}})
        {
            builder.Record().entries_size_ = size;
            CheckRefused(ProgramFileResultCodes::MALFORMED);
        }
    }

    TEST(ProgramRecordTests, AByteAfterTheEntriesIsMalformed)
    {
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);

        builder.Record().entries_[builder.EntriesSize()] = 1;
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Record().entries_[builder.EntriesSize()] = 0;
        builder.Record().entries_[PROGRAM_RECORD_ENTRIES_SIZE - 1] = 1;
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, AProgramNameOfTheWrongFormIsMalformed)
    {
        memset(builder.Record().name_, 'a', sizeof(builder.Record().name_));
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.SetName("net");
        builder.Record().name_[PROGRAM_NAME_LENGTH - 1] = 'x';
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.SetName("");
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.SetName("ne\x01t");
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, ARecordOfAnotherAbiIsRefusedEvenWithGarbage)
    {
        builder.Record().abi_version_ = USER_ABI_VERSION + 1;
        CheckRefused(ProgramFileResultCodes::WRONG_ABI);

        memset(builder.Record().entries_, 0xFF, sizeof(builder.Record().entries_));
        builder.Record().kind_ = 0;
        CheckRefused(ProgramFileResultCodes::WRONG_ABI);
    }

    TEST(ProgramRecordTests, ARecordOfTheWrongMagicOrLengthIsMalformed)
    {
        builder.Record().magic_ = 0;
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Record().magic_ = PROGRAM_RECORD_MAGIC;

        const byte_view record = builder.RecordBytes();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(CheckProgramRecord(record, expected)));
        CheckCode(ProgramFileResultCodes::MALFORMED, CodeOf(CheckProgramRecord(record.first(sizeof(ProgramRecord) - 1), expected)));

        uint8_t padded[sizeof(ProgramRecord) + 1] = {};
        memcpy(padded, record.data(), record.length());
        CheckCode(ProgramFileResultCodes::MALFORMED, CodeOf(CheckProgramRecord(byte_view(padded), expected)));
    }

    TEST(ProgramRecordTests, EntriesSizeIsAcceptedOnlyAtAnEntryBoundary)
    {
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_TEST_ECHO);
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);

        const size_t full = builder.EntriesSize();

        CHECK_EQUAL(3 * sizeof(ProgramRecordEntry), full);

        for (size_t left = full + 1; left-- > 0;)
        {
            builder.Truncate(left);

            const bool at_an_end = ((left % sizeof(ProgramRecordEntry)) == 0);

            CheckCode(at_an_end ? ProgramFileResultCodes::SUCCESS : ProgramFileResultCodes::MALFORMED, CodeOf(Check()));
        }
    }

    TEST(ProgramRecordTests, AnyOtherValueOfAnyByteIsRefusedButInTheProgramsOwnNumbers)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_IPROC_RNG200);
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_TEST_ECHO);
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        uint8_t *const bytes = reinterpret_cast<uint8_t *>(&builder.Record());

        for (size_t at = 0; at < sizeof(ProgramRecord); at++)
        {
            const bool own_number = ((at >= offsetof(ProgramRecord, version_)) && (at < offsetof(ProgramRecord, abi_version_))) ||
                                    ((at >= offsetof(ProgramRecord, state_layout_)) && (at < offsetof(ProgramRecord, entries_size_)));

            const uint32_t changes = (at < PROGRAM_RECORD_FIXED_SIZE + builder.EntriesSize()) ? 0xFF : 1; //  behind the entries any change is the same

            for (uint32_t change = 1; change <= changes; change++)
            {
                bytes[at] ^= static_cast<uint8_t>(change);

                const bool accepted = Check().has_value();

                bytes[at] ^= static_cast<uint8_t>(change);

                if (accepted != own_number)
                {
                    CHECK_EQUAL(SIZE_MAX, at); //  says which byte
                }
            }
        }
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
