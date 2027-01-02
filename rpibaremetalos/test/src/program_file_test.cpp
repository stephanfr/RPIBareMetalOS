// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/program_file.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "uapi/management.h"
#include "uapi/program_record.h"
#include "uapi/user_devices.h"

#include "program_file_fixture.h" //  the sd-card driver's and test-late's record, each with a 100-byte image, signed with the test key
#include "record_builder.h"
#include "signing_keys.h"

namespace
{
    using minstd::byte_view;

    constexpr TrustedKeys KEYS = {.keys_ = SIGNING_KEYS, .count_ = SIGNING_KEY_COUNT};

    constexpr ExpectedProgram SD_CARD = {.name_ = "sd-card",
                                         .most_ = {.devices_ = UserDeviceSet{UserDeviceId::SD_CARD},
                                                   .serves_ = ChannelSet{ChannelId::SD_CARD}}};

    constexpr ExpectedProgram NET = {.name_ = "net",
                                     .most_ = {.devices_ = UserDeviceSet{UserDeviceId::HW_RNG, UserDeviceId::USB},
                                               .serves_ = ChannelSet{ChannelId::VIDEO},
                                               .calls_ = ChannelSet{ChannelId::WIFI, ChannelId::HW_RNG},
                                               .max_heap_ = 0x10000,
                                               .system_ = SystemGroups{SystemGroup::CONSOLE_INPUT}}};

    //  Every id of an enum, so that a program may hold any of them.

    template <typename Id>
    constexpr IdSet<Id> EveryId()
    {
        IdSet<Id> all;

        for (uint32_t id = 0; id < static_cast<uint32_t>(Id::COUNT); id++)
        {
            all.Add(static_cast<Id>(id));
        }

        return all;
    }

    ChannelSet EverySystemChannel()
    {
        ChannelSet all;

        for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
        {
            all.Add(channel.id_);
        }

        return all;
    }

    //  What a table holds at a program's handle, and COUNT or NONE of a handle it has none at.

    constexpr UserDeviceId DeviceAt(const GrantTable &table, uint32_t handle)
    {
        const minstd::optional<UserDeviceId> device = table.Device(handle);

        return device ? *device : UserDeviceId::COUNT;
    }

    constexpr ChannelGrant GrantAt(const GrantTable &table, uint32_t handle)
    {
        const minstd::optional<ChannelGrant> grant = table.Channel(handle);

        return grant ? *grant : ChannelGrant{.channel_ = ChannelId::NONE};
    }

    constexpr uint32_t HandleOf(const minstd::optional<uint32_t> handle)
    {
        return handle ? *handle : UINT32_MAX;
    }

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
            expected.most_ = {.devices_ = EveryId<UserDeviceId>(),
                              .serves_ = EverySystemChannel(),
                              .calls_ = EverySystemChannel(),
                              .max_heap_ = UINT64_MAX,
                              .system_ = EveryId<SystemGroup>(),
                              .serves_any_other_ = true};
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

        const GrantTable &table = opened->grants_.table_;
        const ChannelGrant serves = {.channel_ = ChannelId::SD_CARD, .serves_ = true};

        CHECK_TRUE(serves == GrantAt(table, 0));
        CHECK_EQUAL(static_cast<uint32_t>(ChannelId::NONE), static_cast<uint32_t>(GrantAt(table, 1).channel_));

        CHECK_EQUAL(static_cast<uint32_t>(UserDeviceId::SD_CARD), static_cast<uint32_t>(DeviceAt(table, 0)));
        CHECK_EQUAL(static_cast<uint32_t>(UserDeviceId::COUNT), static_cast<uint32_t>(DeviceAt(table, 1)));

        CHECK_TRUE(ChannelSet{ChannelId::SD_CARD} == table.Served());
        CHECK_TRUE(table.Called().Empty());
        CHECK_TRUE(table.System().Empty());
        CHECK_EQUAL(0u, opened->grants_.max_heap_);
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
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_VIDEO);
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);

        const ProgramGrantsResult grants = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(grants));

        const GrantTable &table = grants->table_;

        //  IPROC_RNG200 and BCM2835_RNG are one device, so its second line adds nothing of its own.
        CHECK_EQUAL(2u, table.Devices().size());
        CHECK_EQUAL(static_cast<uint32_t>(UserDeviceId::HW_RNG), static_cast<uint32_t>(DeviceAt(table, 0)));
        CHECK_EQUAL(static_cast<uint32_t>(UserDeviceId::USB), static_cast<uint32_t>(DeviceAt(table, 1)));

        const ChannelGrant calls = {.channel_ = ChannelId::WIFI, .serves_ = false};
        const ChannelGrant serves = {.channel_ = ChannelId::VIDEO, .serves_ = true};

        CHECK_TRUE(calls == GrantAt(table, 0));
        CHECK_TRUE(serves == GrantAt(table, 1));
        CHECK_EQUAL(static_cast<uint32_t>(ChannelId::NONE), static_cast<uint32_t>(GrantAt(table, 2).channel_));

        CHECK_TRUE(ChannelSet{ChannelId::WIFI} == table.Called());
        CHECK_TRUE(ChannelSet{ChannelId::VIDEO} == table.Served());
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
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_USB);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;
        expected.kind_ = ProgramKind::SERVICE;
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_POWER);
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
        AllowEverything();

        expected.kind_ = ProgramKind::SERVICE;
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;

        CHECK_TRUE(Check()->table_.System().Empty());

        for (uint32_t group = 0; group < static_cast<uint32_t>(SystemGroup::COUNT); group++)
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_SYSTEM, SystemGroupName(static_cast<SystemGroup>(group)));

            const ProgramGrantsResult one = Check();
            const SystemGroups only = {static_cast<SystemGroup>(group)};

            CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(one));
            CHECK_TRUE(one->table_.System() == only);
            CHECK_TRUE(one->table_.Allows(static_cast<SystemGroup>(group)));
        }

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_POWER);
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);

        const ProgramGrantsResult both = Check();
        const SystemGroups power_and_inspect = {SystemGroup::POWER, SystemGroup::INSPECT};

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(both));
        CHECK_TRUE(both->table_.System() == power_and_inspect);
        CHECK_TRUE(both->table_.Allows(SystemGroup::INSPECT));
        CHECK_FALSE(both->table_.Allows(SystemGroup::NETWORK));
    }

    TEST(ProgramRecordTests, AnUnknownSystemNameIsNotAGrant)
    {
        expected.kind_ = ProgramKind::SERVICE;
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;

        for (const minstd::string_view name : {minstd::string_view("Control"), minstd::string_view("controls"), minstd::string_view("control"),
                                               minstd::string_view("console")})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_SYSTEM, name);
            CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);
        }

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, ""); //  an entry without a name is malformed before its type is read
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, AnUnknownDeviceIsRefusedAndAnUnknownNameOfAChannelIsAnotherChannel)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, "toaster");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, "wif");

        const ProgramGrantsResult grants = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(grants));
        CHECK_FALSE(IsSystemChannel(GrantAt(grants->table_, 0).channel_));
        CHECK_TRUE(ChannelName(GrantAt(grants->table_, 0).channel_) == "wif");
    }

    TEST(ProgramRecordTests, AnEntryOfTypeTheKernelDoesntKnowIsRefused)
    {
        for (const uint32_t type : {uint32_t{0}, uint32_t{6}, uint32_t{0xFFFF}})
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
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;
        expected.kind_ = ProgramKind::SERVICE;
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);
        builder.Attribute("text", "one");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);
    }

    TEST(ProgramRecordTests, AChannelGrantTakesTheAttributesTheKernelEnforces)
    {
        AllowEverything();

        expected.kind_ = ProgramKind::APPLICATION;
        builder.Record().kind_ = PROGRAM_KIND_APPLICATION;

        //  None of them: a grant that calls the channel.
        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);

        const ProgramGrantsResult plain = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(plain));
        CHECK_FALSE(GrantAt(plain->table_, 0).rings_);
        CHECK_FALSE(GrantAt(plain->table_, 0).restart_server_);

        //  Each of them alone.
        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("rings");

        const ProgramGrantsResult rings = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(rings));
        CHECK_TRUE(GrantAt(rings->table_, 0).rings_);
        CHECK_FALSE(GrantAt(rings->table_, 0).restart_server_);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("restart-server");

        const ProgramGrantsResult restart = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(restart));
        CHECK_FALSE(GrantAt(restart->table_, 0).rings_);
        CHECK_TRUE(GrantAt(restart->table_, 0).restart_server_);

        //  Both of them.
        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("rings");
        builder.Attribute("restart-server");

        const ProgramGrantsResult both = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(both));
        CHECK_TRUE(GrantAt(both->table_, 0).rings_);
        CHECK_TRUE(GrantAt(both->table_, 0).restart_server_);

        //  Two lines for one channel, and so the second adds what it allows to the first.
        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("rings");
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("restart-server");

        const ProgramGrantsResult joined = Check();
        const ChannelGrant serves = {.channel_ = ChannelId::WIFI, .serves_ = false, .rings_ = true, .restart_server_ = true};

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(joined));
        CHECK_EQUAL(1u, joined->table_.Channels().size());
        CHECK_TRUE(serves == GrantAt(joined->table_, 0));
    }

    TEST(ProgramRecordTests, TheKernelsAttributesAreRefusedWithAValueOrOnAnotherGrant)
    {
        AllowEverything();

        //  One of them with a value, which the kernel does not take.
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("rings", uint64_t{1});
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("rings", minstd::string_view("always"));
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("restart-server", uint64_t{1});
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("restart-server", minstd::string_view("yes"));
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        //  Either of them on a grant of another type.
        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        builder.Attribute("restart-server");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("restart-server");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Record().kind_ = PROGRAM_KIND_SERVICE;
        expected.kind_ = ProgramKind::SERVICE;

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);
        builder.Attribute("rings");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Entry(PROGRAM_ENTRY_SYSTEM, SYSTEM_NAME_INSPECT);
        builder.Attribute("restart-server");
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);
    }

    TEST(ProgramRecordTests, AnAttributeForTheServerIsKeptInTheEntries)
    {
        AllowEverything();

        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("plain");
        builder.Attribute("count", uint64_t{4});
        builder.Attribute("text", minstd::string_view("one"));
        builder.Attribute("restart-server");

        const ProgramGrantsResult grants = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(grants));
        CHECK_TRUE(GrantAt(grants->table_, 0).restart_server_);
        CHECK_TRUE(minstd::equal_bytes(builder.Entries(), grants->entries_));
    }

    //  Its server sees no request for what goes through the rings, so it couldn't keep to the attribute.

    TEST(ProgramRecordTests, AnAttributeForTheServerIsRefusedOnALineWithRings)
    {
        AllowEverything();

        for (const bool rings_first : {true, false})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
            builder.Attribute(rings_first ? "rings" : "plain");
            builder.Attribute(rings_first ? "plain" : "rings");
            CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);
        }

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("rings");
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        builder.Attribute("plain");
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));
    }

    TEST(ProgramRecordTests, WhatAServerUnderstandsIsOneListOfNames)
    {
        AllowEverything();

        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        builder.Attribute("understands", minstd::string_view("read write"));
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Attribute("understands", minstd::string_view("read write"));
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        for (const minstd::string_view list : {minstd::string_view(""), minstd::string_view(" read"), minstd::string_view("read  write"), minstd::string_view("read rings")})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
            builder.Attribute("understands", list);
            CheckRefused(ProgramFileResultCodes::MALFORMED);
        }

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        builder.Attribute("understands");
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_WIFI);
        builder.Attribute("understands", uint64_t{2});
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("understands", minstd::string_view("read write"));
        CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);
    }

    TEST(ProgramRecordTests, HandlesFollowTheOrderOfTheEntries)
    {
        AllowEverything();

        builder.Entry(PROGRAM_ENTRY_SERVE, ChannelName(ChannelId::WIFI));
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Entry(PROGRAM_ENTRY_CHANNEL, ChannelName(ChannelId::HW_RNG));
        builder.Entry(PROGRAM_ENTRY_SERVE, ChannelName(ChannelId::WIFI)); //  the same channel on the same side, so it joins the first
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_SD_CARD);

        const ProgramGrantsResult grants = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(grants));

        const GrantTable &table = grants->table_;

        const ChannelGrant serves = {.channel_ = ChannelId::WIFI, .serves_ = true};
        const ChannelGrant calls = {.channel_ = ChannelId::HW_RNG, .serves_ = false};

        CHECK_TRUE(serves == GrantAt(table, 0));
        CHECK_TRUE(calls == GrantAt(table, 1));
        CHECK_EQUAL(static_cast<uint32_t>(ChannelId::NONE), static_cast<uint32_t>(GrantAt(table, 2).channel_));

        CHECK_EQUAL(static_cast<uint32_t>(UserDeviceId::USB), static_cast<uint32_t>(DeviceAt(table, 0)));
        CHECK_EQUAL(static_cast<uint32_t>(UserDeviceId::SD_CARD), static_cast<uint32_t>(DeviceAt(table, 1)));
        CHECK_EQUAL(static_cast<uint32_t>(UserDeviceId::COUNT), static_cast<uint32_t>(DeviceAt(table, 2)));

        //  The same the other way: the handle a channel or a device of this program is at.
        CHECK_EQUAL(0u, HandleOf(table.HandleToServe(ChannelId::WIFI)));
        CHECK_EQUAL(1u, HandleOf(table.HandleToCall(ChannelId::HW_RNG)));
        CHECK_EQUAL(UINT32_MAX, HandleOf(table.HandleToCall(ChannelId::WIFI)));
        CHECK_EQUAL(0u, HandleOf(table.HandleOf(UserDeviceId::USB)));
        CHECK_EQUAL(1u, HandleOf(table.HandleOf(UserDeviceId::SD_CARD)));

        CHECK_TRUE(ChannelSet{ChannelId::WIFI} == table.Served());
        CHECK_TRUE(ChannelSet{ChannelId::HW_RNG} == table.Called());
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
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_VIDEO);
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
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_VIDEO);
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

                const bool calls_any_name = (at == offsetof(ProgramRecord, entries_)) && (bytes[at] == PROGRAM_ENTRY_CHANNEL);
                const bool accepted = Check().has_value();

                bytes[at] ^= static_cast<uint8_t>(change);

                if (accepted != (own_number || calls_any_name))
                {
                    CHECK_EQUAL(SIZE_MAX, at); //  says which byte
                }
            }
        }
    }

    TEST(ProgramFileTests, AFileOfAnUnknownProgramGivesItsNameAndAllThatItSaysOfIt)
    {
        const NewProgramFileResult opened = OpenNewProgramFile(byte_view(NEW_PROGRAM_FILE_FIXTURE), ProgramKind::DRIVER, KEYS);

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(opened));
        CHECK_TRUE(opened->name_ == "test-late");
        CHECK_TRUE(opened->kind_ == ProgramKind::DRIVER);
        CHECK_TRUE(opened->file_.grants_.at_boot_);
        CHECK_FALSE(opened->file_.grants_.background_);
        CHECK_EQUAL(100u, opened->file_.image_.length());
        CHECK_TRUE(opened->file_.grants_.table_.Served() == ChannelSet{*FindChannel("test-late")});
        CHECK_TRUE(ShapeByServer(opened->file_.grants_.entries_, "test-late") == ChannelShape{.data_size_ = 0x2000});
    }

    TEST(ProgramFileTests, AnUnknownProgramsFileIsCheckedAsAnyOther)
    {
        const byte_view genuine(NEW_PROGRAM_FILE_FIXTURE);

        CheckCode(ProgramFileResultCodes::WRONG_KIND, CodeOf(OpenNewProgramFile(genuine, ProgramKind::SERVICE, KEYS)));
        CheckCode(ProgramFileResultCodes::BAD_SIGNATURE, CodeOf(OpenNewProgramFile(genuine, ProgramKind::DRIVER, {.keys_ = SIGNING_KEYS, .count_ = 0})));
        CheckCode(ProgramFileResultCodes::NOT_SIGNED, CodeOf(OpenNewProgramFile(genuine.first(genuine.length() - 1), ProgramKind::DRIVER, KEYS)));
        CheckCode(ProgramFileResultCodes::MALFORMED, CodeOf(OpenNewProgramFile(byte_view(SIGNED_BAD_RECORD_FIXTURE), ProgramKind::DRIVER, KEYS)));
        CheckCode(ProgramFileResultCodes::MALFORMED, CodeOf(OpenNewProgramFile(byte_view(SIGNED_WITHOUT_IMAGE_FIXTURE), ProgramKind::DRIVER, KEYS)));

        uint8_t altered[sizeof(NEW_PROGRAM_FILE_FIXTURE)];

        memcpy(altered, NEW_PROGRAM_FILE_FIXTURE, sizeof(altered));
        altered[sizeof(altered) - 1] ^= 1;

        CheckCode(ProgramFileResultCodes::BAD_SIGNATURE, CodeOf(OpenNewProgramFile(byte_view(altered), ProgramKind::DRIVER, KEYS)));
    }

    //  The fixture is the SD card driver's genuine file.

    TEST(ProgramFileTests, AnUnknownProgramMayNotServeAChannelOfTheSystems)
    {
        CheckCode(ProgramFileResultCodes::GRANT_NOT_ALLOWED, CodeOf(OpenNewProgramFile(byte_view(file), ProgramKind::DRIVER, KEYS)));
    }

    TEST(ProgramFileTests, NoChannelIsAddedForAFileThatIsNotSigned)
    {
        const uint32_t before = ChannelCount();

        RecordBuilder builder;

        builder.Entry(PROGRAM_ENTRY_SERVE, "unsigned-channel");

        uint8_t altered[sizeof(NEW_PROGRAM_FILE_FIXTURE)];

        memcpy(altered, NEW_PROGRAM_FILE_FIXTURE, sizeof(altered));
        memcpy(altered + PROGRAM_FILE_RECORD_OFFSET, builder.RecordBytes().data(), sizeof(ProgramRecord));

        CheckCode(ProgramFileResultCodes::BAD_SIGNATURE, CodeOf(OpenNewProgramFile(byte_view(altered), ProgramKind::DRIVER, KEYS)));
        CHECK_FALSE(FindChannel("unsigned-channel").has_value());
        CHECK_EQUAL(before, ChannelCount());
    }

    constexpr minstd::string_view LONGEST_NAME = "a-very-long-program-name-xxxxxx";

    void CheckNameOf(minstd::string_view program, ProgramKind kind, minstd::string_view expected)
    {
        const program_file_name name = FileNameOf(program, kind);

        CHECK_EQUAL(expected.length(), name.length());
        CHECK_TRUE(minstd::string_view(name.data(), name.length()) == expected);
    }

    TEST(ProgramFileTests, AProgramsFileIsNamedForItsProgramAndItsKind)
    {
        CHECK_EQUAL(static_cast<size_t>(PROGRAM_NAME_LENGTH - 1), LONGEST_NAME.length());

        CheckNameOf("test-echo", ProgramKind::DRIVER, "test_echo.drv");
        CheckNameOf("sd-card", ProgramKind::DRIVER, "sd_card.drv");
        CheckNameOf("cli", ProgramKind::SERVICE, "cli.svc");
        CheckNameOf("net", ProgramKind::SERVICE, "net.svc");
        CheckNameOf("test-echo", ProgramKind::APPLICATION, "test_echo.exe");
        CheckNameOf(LONGEST_NAME, ProgramKind::DRIVER, "a_very_long_program_name_xxxxxx.drv");
    }

    TEST(ProgramRecordTests, ARunOptionSaysHowTheProgramIsRun)
    {
        expected.kind_ = ProgramKind::SERVICE;
        builder.Record().kind_ = PROGRAM_KIND_SERVICE;

        builder.Clear();
        const ProgramGrantsResult none = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(none));
        CHECK_FALSE(none->at_boot_);
        CHECK_FALSE(none->background_);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_RUN, PROGRAM_RUN_AT_BOOT);

        const ProgramGrantsResult at_boot = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(at_boot));
        CHECK_TRUE(at_boot->at_boot_);
        CHECK_FALSE(at_boot->background_);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_RUN, PROGRAM_RUN_BACKGROUND);

        const ProgramGrantsResult background = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(background));
        CHECK_FALSE(background->at_boot_);
        CHECK_TRUE(background->background_);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_RUN, PROGRAM_RUN_AT_BOOT);
        builder.Entry(PROGRAM_ENTRY_RUN, PROGRAM_RUN_BACKGROUND);

        const ProgramGrantsResult both = Check();

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(both));
        CHECK_TRUE(both->at_boot_);
        CHECK_TRUE(both->background_);
    }

    TEST(ProgramRecordTests, ARunOptionOfAnotherNameIsNotAGrant)
    {
        for (const minstd::string_view name : {minstd::string_view("at_boot"), minstd::string_view("At-boot"), minstd::string_view("atboot"),
                                               minstd::string_view("boot"), minstd::string_view("run")})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_RUN, name);
            CheckRefused(ProgramFileResultCodes::UNKNOWN_GRANT);
        }
    }

    TEST(ProgramRecordTests, ARunOptionDoesNotTakeAnAttribute)
    {
        for (const minstd::string_view name : {minstd::string_view(PROGRAM_RUN_AT_BOOT), minstd::string_view(PROGRAM_RUN_BACKGROUND)})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_RUN, name);
            builder.Attribute("plain");
            CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);

            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_RUN, name);
            builder.Attribute("data-size", uint64_t{0x1000});
            CheckRefused(ProgramFileResultCodes::UNKNOWN_ATTRIBUTE);
        }
    }

    TEST(ProgramRecordTests, AnApplicationIsNotRunAtBootOrInBackground)
    {
        expected.kind_ = ProgramKind::APPLICATION;
        builder.Record().kind_ = PROGRAM_KIND_APPLICATION;

        for (const minstd::string_view name : {minstd::string_view(PROGRAM_RUN_AT_BOOT), minstd::string_view(PROGRAM_RUN_BACKGROUND)})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_RUN, name);
            CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
        }
    }

    TEST(ProgramRecordTests, TheShapeOfAServedChannelIsWhatItsLineSays)
    {
        AllowEverything();

        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-plain");
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-data");
        builder.Attribute("data-size", uint64_t{0x4000});
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-rings");
        builder.Attribute("rings");
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-understood");
        builder.Attribute("understands", minstd::string_view("read write"));
        builder.Attribute("data-size", uint64_t{0x2000});

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        CHECK_TRUE(ChannelShape() == ShapeByServer(builder.Entries(), "shape-plain"));
        CHECK_TRUE(ChannelShape{.data_size_ = 0x4000} == ShapeByServer(builder.Entries(), "shape-data"));
        CHECK_TRUE(PACKET_RINGS == ShapeByServer(builder.Entries(), "shape-rings"));
        CHECK_TRUE(ChannelShape{.data_size_ = 0x2000} == ShapeByServer(builder.Entries(), "shape-understood"));
        CHECK_TRUE(ChannelShape() == ShapeByServer(builder.Entries(), "shape-unknown"));

        //  A size of 0 is what a line without one says.

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-zero");
        builder.Attribute("data-size", uint64_t{0});

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));
        CHECK_TRUE(ChannelShape() == ShapeByServer(builder.Entries(), "shape-zero"));
    }

    TEST(ProgramRecordTests, AStatedShapeOfABadFormIsMalformed)
    {
        AllowEverything();

        for (const uint64_t size : {uint64_t{0x1001}, uint64_t{4097}, uint64_t{CHANNEL_DATA_MAX} + 4096})
        {
            builder.Clear();
            builder.Entry(PROGRAM_ENTRY_SERVE, "shape-bad");
            builder.Attribute("data-size", size);
            CheckRefused(ProgramFileResultCodes::MALFORMED);
        }

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-bad");
        builder.Attribute("data-size");
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-bad");
        builder.Attribute("data-size", minstd::string_view("4096"));
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-bad");
        builder.Attribute("rings", uint64_t{1});
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        //  One shape on one line: either of the two orders.

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-bad");
        builder.Attribute("data-size", uint64_t{0x1000});
        builder.Attribute("rings");
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-bad");
        builder.Attribute("rings");
        builder.Attribute("data-size", uint64_t{0x1000});
        CheckRefused(ProgramFileResultCodes::MALFORMED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-bad");
        builder.Attribute("data-size", uint64_t{0x1000});
        builder.Attribute("data-size", uint64_t{0x2000});
        CheckRefused(ProgramFileResultCodes::MALFORMED);
    }

    TEST(ProgramRecordTests, AShapeIsNotStatedForAChannelOfTheSystems)
    {
        AllowEverything();

        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_CONSOLE);
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_CONSOLE);
        builder.Attribute("data-size", uint64_t{CONSOLE_DATA_SIZE});
        CheckRefused(ProgramFileResultCodes::OTHER_CHANNEL_SHAPE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_VIDEO);
        builder.Attribute("rings");
        CheckRefused(ProgramFileResultCodes::OTHER_CHANNEL_SHAPE);
    }

    TEST(ProgramRecordTests, AChannelKeepsTheShapeItWasRegisteredWith)
    {
        AllowEverything();

        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-kept");
        builder.Attribute("data-size", uint64_t{0x4000});

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        const minstd::optional<ChannelId> channel = FindChannel("shape-kept");

        CHECK_TRUE(channel.has_value());

        if (channel)
        {
            SetChannelShape(*channel, ChannelShape{.data_size_ = 0x4000});
        }

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-kept");
        builder.Attribute("data-size", uint64_t{0x8000});
        CheckRefused(ProgramFileResultCodes::OTHER_CHANNEL_SHAPE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-kept");
        builder.Attribute("rings");
        CheckRefused(ProgramFileResultCodes::OTHER_CHANNEL_SHAPE);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "shape-kept");
        CheckRefused(ProgramFileResultCodes::OTHER_CHANNEL_SHAPE);
    }

    TEST(ProgramRecordTests, AnyProgramMayCallAChannelThatIsNotTheSystemsButNotServeIt)
    {
        builder.Entry(PROGRAM_ENTRY_CHANNEL, "anywhere");
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "anywhere");
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        //  Served because the limits name it, and then because they allow any channel that isn't the system's.

        const minstd::optional<ChannelId> channel = FindChannel("anywhere");

        CHECK_TRUE(channel.has_value());

        if (channel)
        {
            expected.most_.serves_.Add(*channel);
        }

        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, "anywhere-else");
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        expected.most_.serves_any_other_ = true;
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));
    }

    TEST(ProgramRecordTests, AChannelOfTheSystemsIsCalledAndServedOnlyWithinTheLimits)
    {
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_CONSOLE);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_VIDEO);
        CheckCode(ProgramFileResultCodes::SUCCESS, CodeOf(Check()));

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_CONSOLE);
        CheckRefused(ProgramFileResultCodes::GRANT_NOT_ALLOWED);
    }

    TEST(ProgramRecordTests, AnUnknownProgramMayHaveAnyDeviceAndCallButNotServeTheSystemsChannels)
    {
        for (const ProgramKind kind : {ProgramKind::DRIVER, ProgramKind::SERVICE})
        {
            const ProgramLimits most = LimitsOfKind(kind);

            for (uint32_t id = 0; id < static_cast<uint32_t>(UserDeviceId::COUNT); id++)
            {
                CHECK_TRUE(most.devices_.Contains(static_cast<UserDeviceId>(id)));
            }

            for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
            {
                CHECK_TRUE(most.calls_.Contains(channel.id_));
                CHECK_FALSE(most.serves_.Contains(channel.id_));
            }

            CHECK_TRUE(most.serves_any_other_);
        }
    }

    TEST(ProgramRecordTests, OnlyAServiceMayHaveAHeapAndRightsToTheSystem)
    {
        const ProgramLimits driver = LimitsOfKind(ProgramKind::DRIVER);
        const ProgramLimits service = LimitsOfKind(ProgramKind::SERVICE);

        CHECK_EQUAL(0u, driver.max_heap_);
        CHECK_TRUE(service.max_heap_ > 0);

        CHECK_TRUE(driver.system_.Empty());

        for (uint32_t group = 0; group < static_cast<uint32_t>(SystemGroup::COUNT); group++)
        {
            CHECK_TRUE(service.system_.Contains(static_cast<SystemGroup>(group)));
        }
    }
} // namespace
