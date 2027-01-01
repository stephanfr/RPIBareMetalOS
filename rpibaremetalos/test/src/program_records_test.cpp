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
        uint64_t max_heap_ = 0;
        GrantTable grants_;                 //  in the order of their handles
        GrantTable only_with_tests_;
    };

    constexpr ChannelGrant Serves(ChannelId channel)
    {
        return {.channel_ = channel, .serves_ = true};
    }

    constexpr ChannelGrant Calls(ChannelId channel, bool restart_server = false)
    {
        return {.channel_ = channel, .restart_server_ = restart_server};
    }

    constexpr ChannelGrant UsesRingsOf(ChannelId channel)
    {
        return {.channel_ = channel, .rings_ = true, .restart_server_ = true};
    }

    constexpr bool RESTARTS = true;

    const ProgramRights RIGHTS[] = {
        {.file_ = "console", .name_ = "console", .kind_ = ProgramKind::DRIVER,
         .grants_ = GrantTable::Of(UserDeviceId::CONSOLE_UART, Serves(ChannelId::CONSOLE))},
        {.file_ = "hw_rng", .name_ = "hw-rng", .kind_ = ProgramKind::DRIVER,
         .grants_ = GrantTable::Of(UserDeviceId::HW_RNG, Serves(ChannelId::HW_RNG))},
        {.file_ = "sd_card", .name_ = "sd-card", .kind_ = ProgramKind::DRIVER,
         .grants_ = GrantTable::Of(UserDeviceId::SD_CARD, Serves(ChannelId::SD_CARD))},
        {.file_ = "test_echo", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 1,
         .grants_ = GrantTable::Of(UserDeviceId::TEST_TIMER, Serves(ChannelId::TEST_ECHO))},
        {.file_ = "test_echo_failing", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 2,
         .grants_ = GrantTable::Of(Serves(ChannelId::TEST_ECHO))},
        {.file_ = "test_echo_no_device", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 1,
         .grants_ = GrantTable::Of(Serves(ChannelId::TEST_ECHO))},
        {.file_ = "test_echo_no_channel", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 1,
         .grants_ = GrantTable::Of(UserDeviceId::TEST_TIMER)},
        {.file_ = "test_nic", .name_ = "test-nic", .kind_ = ProgramKind::DRIVER,
         .grants_ = GrantTable::Of(Serves(ChannelId::TEST_NIC))},
        {.file_ = "usb", .name_ = "usb", .kind_ = ProgramKind::DRIVER,
         .grants_ = GrantTable::Of(UserDeviceId::USB, Serves(ChannelId::USB))},
        {.file_ = "video", .name_ = "video", .kind_ = ProgramKind::DRIVER,
         .grants_ = GrantTable::Of(UserDeviceId::FRAMEBUFFER, Serves(ChannelId::VIDEO))},
        {.file_ = "wifi", .name_ = "wifi", .kind_ = ProgramKind::DRIVER,
         .grants_ = GrantTable::Of(UserDeviceId::WIFI_SDIO, Serves(ChannelId::WIFI))},
        {.file_ = "cli", .name_ = "cli", .kind_ = ProgramKind::SERVICE, .max_heap_ = 4 * MB,
         .grants_ = GrantTable::Of(Calls(ChannelId::FILESYSTEM, RESTARTS), Calls(ChannelId::NETWORK, RESTARTS), Calls(ChannelId::USB, RESTARTS),
                                   SystemGroup::POWER, SystemGroup::PROGRAMS, SystemGroup::UPDATE, SystemGroup::NETWORK, SystemGroup::INSPECT,
                                   SystemGroup::CONSOLE_INPUT),
         .only_with_tests_ = GrantTable::Of(Calls(ChannelId::TEST_NIC), SystemGroup::MODULES)},
        {.file_ = "filesystem", .name_ = "filesystem", .kind_ = ProgramKind::SERVICE, .state_layout_ = ServiceState<1>::LAYOUT, .max_heap_ = 4 * MB,
         .grants_ = GrantTable::Of(Serves(ChannelId::FILESYSTEM), Calls(ChannelId::SD_CARD, RESTARTS))},
        {.file_ = "network", .name_ = "network", .kind_ = ProgramKind::SERVICE, .state_layout_ = NETWORK_STATE_LAYOUT, .max_heap_ = 5 * MB,
         .grants_ = GrantTable::Of(Serves(ChannelId::NETWORK), UsesRingsOf(ChannelId::WIFI)),
         .only_with_tests_ = GrantTable::Of(UsesRingsOf(ChannelId::TEST_NIC))}};

    template <typename Id>
    IdSet<Id> Every()
    {
        IdSet<Id> all;

        for (uint32_t id = 0; id < static_cast<uint32_t>(Id::COUNT); id++)
        {
            all.Add(static_cast<Id>(id));
        }

        return all;
    }

    const ProgramLimits EVERYTHING = {.devices_ = Every<UserDeviceId>(), .serves_ = Every<ChannelId>(), .calls_ = Every<ChannelId>(), .max_heap_ = UINT64_MAX,
                                      .system_ = Every<SystemGroup>()};

    //  What a program is to have in one build.

    GrantTable MeantFor(const ProgramRights &rights, bool with_tests)
    {
        GrantTable meant = rights.grants_;

        if (with_tests)
        {
            for (const ChannelGrant &channel : rights.only_with_tests_.Channels())
            {
                meant.Add(channel);
            }

            rights.only_with_tests_.System().ForEach([&meant](SystemGroup group)
                                                     {
                                                         meant.Add(group);
                                                         return true;
                                                     });
        }

        return meant;
    }

    void CheckSame(const GrantTable &meant, const GrantTable &granted, const char *file)
    {
        CHECK_EQUAL_TEXT(meant.Devices().size(), granted.Devices().size(), file);
        CHECK_EQUAL_TEXT(meant.Channels().size(), granted.Channels().size(), file);
        CHECK_TEXT(meant.System() == granted.System(), file);

        for (uint32_t handle = 0; handle < meant.Devices().size(); handle++)
        {
            CHECK_TEXT(*meant.Device(handle) == *granted.Device(handle), file);
        }

        for (uint32_t handle = 0; handle < meant.Channels().size(); handle++)
        {
            CHECK_TEXT(*meant.Channel(handle) == *granted.Channel(handle), file);
        }
    }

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

                CheckSame(MeantFor(rights, built.with_tests_), grants->table_, built.file_);
                CHECK_EQUAL_TEXT(rights.max_heap_, grants->max_heap_, built.file_);
                CHECK_EQUAL_TEXT(rights.state_layout_, record.le32(offsetof(ProgramRecord, state_layout_)), built.file_);

                checked++;
            }
        }

        CHECK_EQUAL(2 * sizeof(RIGHTS) / sizeof(RIGHTS[0]), checked);
        CHECK_EQUAL(sizeof(BUILT_RECORDS) / sizeof(BUILT_RECORDS[0]), checked);
    }
} // namespace
