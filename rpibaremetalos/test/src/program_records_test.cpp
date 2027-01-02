// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/program_file.h"

#include <stddef.h>

#include "services/record_entries.h"
#include "task/channel_scopes.h"
#include "uapi/channels.h"
#include "uapi/filesystem.h"
#include "uapi/management.h"
#include "uapi/network.h"
#include "uapi/program_record.h"
#include "uapi/usb.h"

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
        string_view understands_;           //  of its clients' attributes, as the one channel's server
        ChannelShape shape_;                //  as its line that serves the one channel gives it
        bool at_boot_ = false;
        bool background_ = false;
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

    //  A channel that isn't the system's has its id from the first record that names it, so the table is made when a test asks for it.

    ChannelId Named(string_view channel)
    {
        return *FindOrAddChannel(channel);
    }

    const auto &Rights()
    {
        constexpr ChannelShape SIZE_64_KB = {.data_size_ = 64 * 1024};

        static const ChannelId test_echo = Named(CHANNEL_NAME_TEST_ECHO);
        static const ChannelId test_nic = Named(CHANNEL_NAME_TEST_NIC);

        static const ProgramRights RIGHTS[] = {
            {.file_ = "console", .name_ = "console", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::CONSOLE_UART, Serves(ChannelId::CONSOLE))},
            {.file_ = "hw_rng", .name_ = "hw-rng", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::HW_RNG, Serves(ChannelId::HW_RNG))},
            {.file_ = "sd_card", .name_ = "sd-card", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::SD_CARD, Serves(ChannelId::SD_CARD))},
            {.file_ = "test_echo", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 1,
             .grants_ = GrantTable::Of(UserDeviceId::TEST_TIMER, Serves(test_echo)), .understands_ = TEST_ECHO_SCOPE, .shape_ = SIZE_64_KB},
            {.file_ = "test_echo_failing", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 2,
             .grants_ = GrantTable::Of(Serves(test_echo)), .shape_ = SIZE_64_KB},
            {.file_ = "test_echo_no_device", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 1,
             .grants_ = GrantTable::Of(Serves(test_echo)), .shape_ = SIZE_64_KB},
            {.file_ = "test_echo_no_channel", .name_ = "test-echo", .kind_ = ProgramKind::DRIVER, .state_layout_ = 1,
             .grants_ = GrantTable::Of(UserDeviceId::TEST_TIMER)},
            {.file_ = "test_nic", .name_ = "test-nic", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(Serves(test_nic)), .shape_ = PACKET_RINGS},
            {.file_ = "test_boot", .name_ = "test-boot", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(Serves(Named("test-boot"))), .at_boot_ = true, .background_ = true},
            {.file_ = "test_late", .name_ = "test-late", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(Serves(Named("test-late"))), .shape_ = {.data_size_ = 0x2000}, .at_boot_ = true},
            {.file_ = "usb", .name_ = "usb", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::USB, Serves(ChannelId::USB)), .understands_ = USB_UNDERSTANDS},
            {.file_ = "video", .name_ = "video", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::FRAMEBUFFER, Serves(ChannelId::VIDEO))},
            {.file_ = "wifi", .name_ = "wifi", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::WIFI_SDIO, Serves(ChannelId::WIFI))},
            {.file_ = "cli", .name_ = "cli", .kind_ = ProgramKind::SERVICE, .max_heap_ = 4 * MB,
             .grants_ = GrantTable::Of(Calls(ChannelId::FILESYSTEM, RESTARTS), Calls(ChannelId::NETWORK, RESTARTS), Calls(ChannelId::USB, RESTARTS),
                                       SystemGroup::POWER, SystemGroup::PROGRAMS, SystemGroup::UPDATE, SystemGroup::NETWORK, SystemGroup::INSPECT,
                                       SystemGroup::CONSOLE_INPUT),
             .only_with_tests_ = GrantTable::Of(Calls(test_nic), Calls(Named("test-late")), SystemGroup::MODULES)},
            {.file_ = "filesystem", .name_ = "filesystem", .kind_ = ProgramKind::SERVICE, .state_layout_ = ServiceState<1>::LAYOUT, .max_heap_ = 4 * MB,
             .grants_ = GrantTable::Of(Serves(ChannelId::FILESYSTEM), Calls(ChannelId::SD_CARD, RESTARTS)), .understands_ = FILESYSTEM_UNDERSTANDS},
            {.file_ = "network", .name_ = "network", .kind_ = ProgramKind::SERVICE, .state_layout_ = NETWORK_STATE_LAYOUT, .max_heap_ = 5 * MB,
             .grants_ = GrantTable::Of(Serves(ChannelId::NETWORK), UsesRingsOf(ChannelId::WIFI)),
             .only_with_tests_ = GrantTable::Of(UsesRingsOf(test_nic)), .understands_ = NETWORK_UNDERSTANDS},

            //  The tests' programs, which no release has.

            {.file_ = "timer_owner", .name_ = "timer-owner", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::TEST_TIMER, Calls(test_echo))},
            {.file_ = "timer_only", .name_ = "timer-only", .kind_ = ProgramKind::DRIVER, .grants_ = GrantTable::Of(UserDeviceId::TEST_TIMER)},
            {.file_ = "echo_client", .name_ = "echo-client", .kind_ = ProgramKind::APPLICATION, .grants_ = GrantTable::Of(Calls(test_echo))},
            {.file_ = "echo_restarter", .name_ = "echo-restarter", .kind_ = ProgramKind::APPLICATION,
             .grants_ = GrantTable::Of(Calls(test_echo, RESTARTS))},
            {.file_ = "echo_server", .name_ = "echo-server", .kind_ = ProgramKind::DRIVER, .grants_ = GrantTable::Of(Serves(test_echo)), .shape_ = SIZE_64_KB},
            {.file_ = "echo_cycle", .name_ = "echo-cycle", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(Serves(test_echo), Calls(test_echo)), .shape_ = SIZE_64_KB},
            {.file_ = "ring_server", .name_ = "ring-server", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(Serves(test_echo), UsesRingsOf(test_nic)), .shape_ = SIZE_64_KB},
            {.file_ = "ring_client", .name_ = "ring-client", .kind_ = ProgramKind::APPLICATION,
             .grants_ = GrantTable::Of(UsesRingsOf(test_nic), ChannelGrant{.channel_ = test_echo, .rings_ = true})},
            {.file_ = "ring_refused", .name_ = "ring-refused", .kind_ = ProgramKind::APPLICATION,
             .grants_ = GrantTable::Of(Calls(test_nic), ChannelGrant{.channel_ = test_echo, .rings_ = true})},
            {.file_ = "socket_client", .name_ = "socket-client", .kind_ = ProgramKind::APPLICATION, .grants_ = GrantTable::Of(Calls(ChannelId::NETWORK))},
            {.file_ = "scoped_echo", .name_ = "scoped-echo", .kind_ = ProgramKind::APPLICATION,
             .grants_ = GrantTable::Of(Calls(test_echo, RESTARTS))},
            {.file_ = "scoped_files", .name_ = "scoped-files", .kind_ = ProgramKind::APPLICATION, .grants_ = GrantTable::Of(Calls(ChannelId::FILESYSTEM))},
            {.file_ = "scoped_root", .name_ = "scoped-root", .kind_ = ProgramKind::APPLICATION, .grants_ = GrantTable::Of(Calls(ChannelId::FILESYSTEM))},
            {.file_ = "scoped_network", .name_ = "scoped-network", .kind_ = ProgramKind::APPLICATION, .grants_ = GrantTable::Of(Calls(ChannelId::NETWORK))},

            //  Refused by the kernel, each for what it takes: these are well formed.

            {.file_ = "test_takes_channel", .name_ = "test-takes-channel", .kind_ = ProgramKind::DRIVER, .grants_ = GrantTable::Of(Serves(test_echo)),
             .shape_ = SIZE_64_KB},
            {.file_ = "test_takes_device", .name_ = "test-takes-device", .kind_ = ProgramKind::DRIVER,
             .grants_ = GrantTable::Of(UserDeviceId::SD_CARD, Serves(Named("test-takes-device")))},
            {.file_ = "test_takes_system", .name_ = "test-takes-system", .kind_ = ProgramKind::DRIVER, .grants_ = GrantTable::Of(Serves(ChannelId::VIDEO))}};

        return RIGHTS;
    }

    string_view UnderstoodOn(string_view channel)
    {
        for (const ProgramRights &rights : Rights())
        {
            if (rights.name_ == channel)
            {
                return rights.understands_;         //  a server has its channel's name, and the first row of a name is the one in use
            }
        }

        return {};
    }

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

    ProgramLimits Everything()
    {
        ProgramLimits all = {.devices_ = Every<UserDeviceId>(), .max_heap_ = UINT64_MAX, .system_ = Every<SystemGroup>(), .serves_any_other_ = true};

        for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
        {
            all.serves_.Add(channel.id_);
            all.calls_.Add(channel.id_);
        }

        return all;
    }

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

        for (const ProgramRights &rights : Rights())
        {
            for (const BuiltRecord &built : BUILT_RECORDS)
            {
                if (string_view(built.file_) != rights.file_)
                {
                    continue;
                }

                const ExpectedProgram expected = {.name_ = rights.name_, .kind_ = rights.kind_, .most_ = Everything()};
                const byte_view record(built.bytes_);
                const ProgramGrantsResult grants = CheckProgramRecord(record, expected);

                CHECK_TEXT(grants.has_value(), built.file_);

                CheckSame(MeantFor(rights, built.with_tests_), grants->table_, built.file_);
                CHECK_EQUAL_TEXT(rights.max_heap_, grants->max_heap_, built.file_);
                CHECK_EQUAL_TEXT(rights.state_layout_, record.le32(offsetof(ProgramRecord, state_layout_)), built.file_);

                CHECK_TEXT(rights.at_boot_ == grants->at_boot_, built.file_);
                CHECK_TEXT(rights.background_ == grants->background_, built.file_);

                for (const ChannelGrant &channel : grants->table_.Channels())
                {
                    const string_view name = ChannelName(channel.channel_);

                    if (channel.serves_)
                    {
                        CHECK_TEXT(UnderstoodByServer(grants->entries_, name) == rights.understands_, built.file_);
                        CHECK_TEXT(ShapeByServer(grants->entries_, name) == rights.shape_, built.file_);
                    }
                    else
                    {
                        CHECK_TEXT(ChannelScopes(grants->entries_, name).UnderstoodBy(UnderstoodOn(name)), built.file_);
                    }
                }

                checked++;
            }
        }

        CHECK_EQUAL(2 * sizeof(Rights()) / sizeof(Rights()[0]), checked);
        CHECK_EQUAL(sizeof(BUILT_RECORDS) / sizeof(BUILT_RECORDS[0]), checked);
    }
} // namespace
