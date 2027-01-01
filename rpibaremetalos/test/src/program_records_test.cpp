// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/program_file.h"

#include <stddef.h>

#include "uapi/management.h"
#include "uapi/program_record.h"

#include "../../userland/services/filesystem/service_state.h"
#include "../../userland/services/network/network_state_layout.h"

#include "program_records_fixture.h" //  every program's record, made by the build's tool

namespace
{
    using minstd::byte_view;
    using minstd::string_view;

    constexpr uint64_t MB = 1024 * 1024;

    //  What each program is meant to have.  A new right belongs here as well as in the program's record.

    struct ProgramRights
    {
        string_view file_;
        string_view name_;
        ProgramKind kind_;
        uint32_t state_layout_ = 0;
        ProgramGrants grants_;
        ChannelCapabilities only_with_tests_ = NO_CHANNEL_CAPABILITIES;     //  of the channels it calls
    };

    constexpr ProgramRights RIGHTS[] = {
        {.file_ = "console", .name_ = "console", .kind_ = ProgramKind::DRIVER,
         .grants_ = {.devices_ = CapabilityFor(UserDeviceId::CONSOLE_UART), .channels_ = {.serves_ = CapabilityFor(ChannelId::CONSOLE)}}},
        {.file_ = "hw_rng", .name_ = "hw-rng", .kind_ = ProgramKind::DRIVER,
         .grants_ = {.devices_ = CapabilityFor(UserDeviceId::HW_RNG), .channels_ = {.serves_ = CapabilityFor(ChannelId::HW_RNG)}}},
        {.file_ = "sd_card", .name_ = "sd-card", .kind_ = ProgramKind::DRIVER,
         .grants_ = {.devices_ = CapabilityFor(UserDeviceId::SD_CARD), .channels_ = {.serves_ = CapabilityFor(ChannelId::SD_CARD)}}},
        {.file_ = "test_echo", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 1,
         .grants_ = {.channels_ = {.serves_ = CapabilityFor(ChannelId::TEST_ECHO)}}},
        {.file_ = "test_echo_failing", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 2,
         .grants_ = {.channels_ = {.serves_ = CapabilityFor(ChannelId::TEST_ECHO)}}},
        {.file_ = "test_nic", .name_ = "test-nic", .kind_ = ProgramKind::DRIVER,
         .grants_ = {.channels_ = {.serves_ = CapabilityFor(ChannelId::TEST_NIC)}}},
        {.file_ = "usb", .name_ = "usb", .kind_ = ProgramKind::DRIVER,
         .grants_ = {.devices_ = CapabilityFor(UserDeviceId::USB), .channels_ = {.serves_ = CapabilityFor(ChannelId::USB)}}},
        {.file_ = "video", .name_ = "video", .kind_ = ProgramKind::DRIVER,
         .grants_ = {.devices_ = CapabilityFor(UserDeviceId::FRAMEBUFFER), .channels_ = {.serves_ = CapabilityFor(ChannelId::VIDEO)}}},
        {.file_ = "wifi", .name_ = "wifi", .kind_ = ProgramKind::DRIVER,
         .grants_ = {.devices_ = CapabilityFor(UserDeviceId::WIFI_SDIO), .channels_ = {.serves_ = CapabilityFor(ChannelId::WIFI)}}},
        {.file_ = "cli", .name_ = "cli", .kind_ = ProgramKind::SERVICE,
         .grants_ = {.channels_ = {.calls_ = CapabilityFor(ChannelId::FILESYSTEM) | CapabilityFor(ChannelId::NETWORK) | CapabilityFor(ChannelId::USB)},
                     .max_heap_ = 4 * MB,
                     .system_ = SYSTEM_CONTROL | SYSTEM_CONSOLE_INPUT | SYSTEM_INSPECT},
         .only_with_tests_ = CapabilityFor(ChannelId::TEST_NIC)},
        {.file_ = "filesystem", .name_ = "filesystem", .kind_ = ProgramKind::SERVICE, .state_layout_ = ServiceState<1>::LAYOUT,
         .grants_ = {.channels_ = {.serves_ = CapabilityFor(ChannelId::FILESYSTEM), .calls_ = CapabilityFor(ChannelId::SD_CARD)}, .max_heap_ = 4 * MB}},
        {.file_ = "network", .name_ = "network", .kind_ = ProgramKind::SERVICE, .state_layout_ = NETWORK_STATE_LAYOUT,
         .grants_ = {.channels_ = {.serves_ = CapabilityFor(ChannelId::NETWORK), .calls_ = CapabilityFor(ChannelId::WIFI)}, .max_heap_ = 5 * MB},
         .only_with_tests_ = CapabilityFor(ChannelId::TEST_NIC)}};

    constexpr ProgramGrants EVERYTHING = {.devices_ = UINT32_MAX, .channels_ = {.serves_ = UINT32_MAX, .calls_ = UINT32_MAX}, .max_heap_ = UINT64_MAX, .system_ = UINT32_MAX};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ProgramRecordsTests)
    {};
#pragma GCC diagnostic pop

    TEST(ProgramRecordsTests, EveryProgramAsksForExactlyItsRights)
    {
        size_t checked = 0;

        for (const ProgramRights &rights : RIGHTS)
        {
            for (const BuiltRecord &built : BUILT_RECORDS)
            {
                if (string_view(built.file_) != rights.file_)
                {
                    continue;
                }

                const ExpectedProgram expected = {.name_ = rights.name_, .kind_ = rights.kind_, .most_ = EVERYTHING};
                const byte_view record(built.bytes_);
                const ProgramGrantsResult grants = CheckProgramRecord(record, expected);

                CHECK_TEXT(grants.has_value(), built.file_);

                const ChannelCapabilities calls = rights.grants_.channels_.calls_ | (built.with_tests_ ? rights.only_with_tests_ : NO_CHANNEL_CAPABILITIES);

                CHECK_EQUAL_TEXT(rights.grants_.devices_, grants->devices_, built.file_);
                CHECK_EQUAL_TEXT(rights.grants_.channels_.serves_, grants->channels_.serves_, built.file_);
                CHECK_EQUAL_TEXT(calls, grants->channels_.calls_, built.file_);
                CHECK_EQUAL_TEXT(rights.grants_.max_heap_, grants->max_heap_, built.file_);
                CHECK_EQUAL_TEXT(rights.grants_.system_, grants->system_, built.file_);
                CHECK_EQUAL_TEXT(rights.state_layout_, record.le32(offsetof(ProgramRecord, state_layout_)), built.file_);

                checked++;
            }
        }

        CHECK_EQUAL(2 * sizeof(RIGHTS) / sizeof(RIGHTS[0]), checked);
        CHECK_EQUAL(sizeof(BUILT_RECORDS) / sizeof(BUILT_RECORDS[0]), checked);
    }
} // namespace
