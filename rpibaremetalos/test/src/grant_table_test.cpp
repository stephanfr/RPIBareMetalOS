// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <stddef.h>
#include <stdint.h>

#include "task/channel_graph.h"
#include "task/grant_table.h"
#include "task/system_groups.h"

namespace
{
    enum class TestId : uint32_t
    {
        COUNT = 40
    };

    using TestSet = IdSet<TestId>;

    constexpr uint32_t TEST_IDS = static_cast<uint32_t>(TestId::COUNT);
    constexpr uint32_t GROUP_IDS = static_cast<uint32_t>(SystemGroup::COUNT);

    constexpr TestId IdAt(uint32_t id)
    {
        return static_cast<TestId>(id);
    }

    constexpr ChannelId ChannelAt(uint32_t id)
    {
        return static_cast<ChannelId>(id);
    }

    constexpr UserDeviceId DeviceAt(uint32_t id)
    {
        return static_cast<UserDeviceId>(id);
    }

    ChannelSet Only(ChannelId id)
    {
        return ChannelSet{id};
    }

    UserDeviceSet DeviceOnly(uint32_t id)
    {
        return UserDeviceSet{DeviceAt(id)};
    }

    constexpr ChannelGrant Serving(ChannelId channel, bool rings = false, bool restart_server = false)
    {
        return ChannelGrant{channel, true, rings, restart_server};
    }

    constexpr ChannelGrant Calling(ChannelId channel, bool rings = false, bool restart_server = false)
    {
        return ChannelGrant{channel, false, rings, restart_server};
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(IdSetTests) {};
    TEST_GROUP(GrantTableTests) {};
    TEST_GROUP(SystemGroupTests) {};
#pragma GCC diagnostic pop

    TEST(IdSetTests, StartsEmpty)
    {
        TestSet set;

        CHECK_TRUE(set.Empty());
        CHECK_TRUE(set == TestSet());
        CHECK_FALSE(set.Contains(IdAt(0)));
        CHECK_FALSE(set.Contains(IdAt(TEST_IDS - 1)));
        CHECK_TRUE(set.Contains(TestSet()));
    }

    TEST(IdSetTests, AddsAndHoldsEveryIdAndNoOther)
    {
        for (uint32_t id = 0; id < TEST_IDS; id++)
        {
            const TestSet set{IdAt(id)};

            CHECK_TRUE(set.Contains(IdAt(id)));
            CHECK_FALSE(set.Empty());

            for (uint32_t other = 0; other < TEST_IDS; other++)
            {
                CHECK_TRUE(set.Contains(IdAt(other)) == (other == id));
            }
        }

        TestSet all;

        for (uint32_t id = 0; id < TEST_IDS; id++)
        {
            all.Add(IdAt(id));
        }

        CHECK_FALSE(all.Empty());

        for (uint32_t id = 0; id < TEST_IDS; id++)
        {
            CHECK_TRUE(all.Contains(IdAt(id)));
        }

        all.Add(IdAt(0));
        CHECK_TRUE(all.Contains(IdAt(0)));
        CHECK_FALSE(all.Empty());
    }

    TEST(IdSetTests, CountAndBeyondAreNeverMembers)
    {
        TestSet set;

        set.Add(IdAt(TEST_IDS));
        CHECK_TRUE(set.Empty());
        CHECK_FALSE(set.Contains(IdAt(TEST_IDS)));

        set.Add(IdAt(TEST_IDS + 1));
        set.Add(IdAt(TEST_IDS + 100));
        set.Add(IdAt(UINT32_MAX));

        CHECK_TRUE(set.Empty());
        CHECK_TRUE(set == TestSet());
        CHECK_FALSE(set.Contains(IdAt(TEST_IDS)));
        CHECK_FALSE(set.Contains(IdAt(TEST_IDS + 1)));
        CHECK_FALSE(set.Contains(IdAt(TEST_IDS + 100)));
        CHECK_FALSE(set.Contains(IdAt(UINT32_MAX)));
        CHECK_FALSE(set.Contains(IdAt(TEST_IDS - 1)));
    }

    TEST(IdSetTests, ContainsASetAsASubset)
    {
        const TestSet a{IdAt(0), IdAt(2)};
        const TestSet b{IdAt(0)};
        const TestSet none;
        const TestSet c{IdAt(0), IdAt(2), IdAt(3)};

        CHECK_TRUE(a.Contains(a));
        CHECK_TRUE(a.Contains(b));
        CHECK_TRUE(a.Contains(none));
        CHECK_TRUE(b.Contains(b));
        CHECK_TRUE(b.Contains(none));
        CHECK_TRUE(c.Contains(a));
        CHECK_FALSE(a.Contains(c));
        CHECK_FALSE(b.Contains(a));
        CHECK_FALSE(none.Contains(b));
        CHECK_FALSE(a.Contains(TestSet{IdAt(1)}));
    }

    TEST(IdSetTests, OrIsTheUnion)
    {
        const TestSet a{IdAt(0), IdAt(2)};
        const TestSet b{IdAt(2), IdAt(3)};
        const TestSet none;
        const TestSet both = a | b;

        CHECK_TRUE(both.Contains(IdAt(0)));
        CHECK_TRUE(both.Contains(IdAt(2)));
        CHECK_TRUE(both.Contains(IdAt(3)));
        CHECK_FALSE(both.Contains(IdAt(TEST_IDS - 1)));
        CHECK_TRUE(both.Contains(a));
        CHECK_TRUE(both.Contains(b));
        CHECK_FALSE(a.Contains(both));
        CHECK_TRUE((a | none) == a);
        CHECK_TRUE((none | b) == b);
        CHECK_TRUE((a | a) == a);
        CHECK_TRUE((a | b) == (b | a));
    }

    TEST(IdSetTests, EqualComparesTheMembersNotTheirOrder)
    {
        const TestSet a{IdAt(1), IdAt(0)};
        const TestSet b{IdAt(0), IdAt(1)};
        const TestSet c{IdAt(0)};

        CHECK_TRUE(TestSet() == TestSet());
        CHECK_TRUE(a == b);
        CHECK_FALSE(a == c);
        CHECK_FALSE(c == a);
        CHECK_TRUE((a | c) == a);
        CHECK_TRUE((c | TestSet{IdAt(3)}) != a);
    }

    TEST(IdSetTests, ForEachVisitsEveryMemberInOrderOnce)
    {
        const TestSet set{IdAt(3), IdAt(1), IdAt(0)};

        int visits = 0;
        int order[4] = {-1, -1, -1, -1};

        CHECK_TRUE(set.ForEach([&order, &visits](TestId id)
                               {
                                   order[visits] = static_cast<int>(id);
                                   visits++;
                                   return true;
                               }));

        CHECK_EQUAL(3, visits);
        CHECK_EQUAL(0, order[0]);
        CHECK_EQUAL(1, order[1]);
        CHECK_EQUAL(3, order[2]);

        visits = 0;

        CHECK_TRUE(TestSet().ForEach([&visits](TestId)
                                        {
                                            visits++;
                                            return true;
                                        }));

        CHECK_EQUAL(0, visits);
    }

    TEST(IdSetTests, ForEachStopsWhenTheActionReturnsFalse)
    {
        const TestSet set{IdAt(0), IdAt(2), IdAt(4)};

        int visits = 0;

        CHECK_FALSE(set.ForEach([&visits](TestId id)
                                {
                                    visits++;
                                    return id != IdAt(2);
                                }));

        CHECK_EQUAL(2, visits);

        visits = 0;

        CHECK_TRUE(set.ForEach([&visits](TestId)
                               {
                                   visits++;
                                   return true;
                               }));

        CHECK_EQUAL(3, visits);
    }

    TEST(GrantTableTests, AnEmptyTableGrantsNothing)
    {
        GrantTable table;

        CHECK_EQUAL(static_cast<size_t>(0), table.Channels().size());
        CHECK_EQUAL(static_cast<size_t>(0), table.Devices().size());
        CHECK_TRUE(table.Served().Empty());
        CHECK_TRUE(table.Called().Empty());

        CHECK_FALSE(table.Channel(0).has_value());
        CHECK_FALSE(table.Channel(1).has_value());
        CHECK_FALSE(table.Channel(static_cast<uint32_t>(GrantTable::MAX_CHANNELS)).has_value());
        CHECK_FALSE(table.Channel(UINT32_MAX).has_value());

        CHECK_FALSE(table.Device(0).has_value());
        CHECK_FALSE(table.Device(UINT32_MAX).has_value());

        for (uint32_t group = 0; group < GROUP_IDS; group++)
        {
            CHECK_FALSE(table.Allows(static_cast<SystemGroup>(group)));
        }

        CHECK_TRUE(table.Covers(ChannelSet(), UserDeviceSet()));
        CHECK_FALSE(table.Covers(Only(ChannelAt(0)), UserDeviceSet()));
        CHECK_FALSE(table.Covers(ChannelSet(), DeviceOnly(0)));
    }

    TEST(GrantTableTests, AllowsOnlyTheGroupsItWasGiven)
    {
        GrantTable table;

        table.Add(SystemGroup::NETWORK);

        CHECK_TRUE(table.Allows(SystemGroup::NETWORK));
        CHECK_FALSE(table.Allows(SystemGroup::POWER));
        CHECK_FALSE(table.Allows(SystemGroup::INSPECT));
        CHECK_FALSE(table.Allows(SystemGroup::COUNT));
        CHECK_TRUE(table.System().Contains(SystemGroup::NETWORK));
    }

    TEST(GrantTableTests, HandlesAreNumberedInTheOrderTheyWereAdded)
    {
        GrantTable table;

        CHECK_TRUE(table.Add(Serving(ChannelId::CONSOLE)));
        CHECK_TRUE(table.Add(Calling(ChannelId::USB)));
        CHECK_TRUE(table.Add(Serving(ChannelId::SD_CARD)));
        CHECK_TRUE(table.Add(DeviceAt(0)));
        CHECK_TRUE(table.Add(DeviceAt(1)));

        CHECK_EQUAL(static_cast<size_t>(3), table.Channels().size());
        CHECK_EQUAL(static_cast<size_t>(2), table.Devices().size());

        CHECK_EQUAL(static_cast<int>(ChannelId::CONSOLE), static_cast<int>((*table.Channel(0)).channel_));
        CHECK_EQUAL(static_cast<int>(ChannelId::USB), static_cast<int>((*table.Channel(1)).channel_));
        CHECK_EQUAL(static_cast<int>(ChannelId::SD_CARD), static_cast<int>((*table.Channel(2)).channel_));

        CHECK_TRUE(*table.Channel(0) == Serving(ChannelId::CONSOLE));
        CHECK_TRUE(*table.Channel(1) == Calling(ChannelId::USB));
        CHECK_TRUE(*table.Channel(2) == Serving(ChannelId::SD_CARD));

        CHECK_EQUAL(static_cast<int>(DeviceAt(0)), static_cast<int>(*table.Device(0)));
        CHECK_EQUAL(static_cast<int>(DeviceAt(1)), static_cast<int>(*table.Device(1)));

        CHECK_TRUE(table.HandleToServe(ChannelId::CONSOLE).has_value());
        CHECK_TRUE(table.HandleToCall(ChannelId::USB).has_value());
        CHECK_TRUE(table.Served().Contains(ChannelId::CONSOLE));
        CHECK_TRUE(table.Called().Contains(ChannelId::USB));
    }

    TEST(GrantTableTests, TheSameChannelServedAndCalledHasTwoHandles)
    {
        GrantTable table;

        table.Add(Serving(ChannelId::CONSOLE));
        table.Add(Calling(ChannelId::CONSOLE));

        CHECK_EQUAL(static_cast<size_t>(2), table.Channels().size());
        CHECK_TRUE(table.HandleToServe(ChannelId::CONSOLE).has_value());
        CHECK_TRUE(table.HandleToCall(ChannelId::CONSOLE).has_value());
        CHECK_EQUAL(static_cast<uint32_t>(0), *table.HandleToServe(ChannelId::CONSOLE));
        CHECK_EQUAL(static_cast<uint32_t>(1), *table.HandleToCall(ChannelId::CONSOLE));
        CHECK_TRUE(table.Served().Contains(ChannelId::CONSOLE));
        CHECK_TRUE(table.Called().Contains(ChannelId::CONSOLE));
    }

    TEST(GrantTableTests, AddingTheSameChannelAndSideAgainKeepsTheHandleAndJoinsTheFlags)
    {
        GrantTable table;

        CHECK_TRUE(table.Add(Serving(ChannelId::WIFI, true, false)));
        CHECK_TRUE(table.Add(Serving(ChannelId::WIFI, false, true)));

        CHECK_EQUAL(static_cast<size_t>(1), table.Channels().size());

        const ChannelGrant joined = *table.Channel(0);

        CHECK_TRUE(joined.serves_);
        CHECK_TRUE(joined.rings_);
        CHECK_TRUE(joined.restart_server_);

        CHECK_TRUE(table.Add(Serving(ChannelId::WIFI)));

        CHECK_EQUAL(static_cast<size_t>(1), table.Channels().size());

        const ChannelGrant still = *table.Channel(0);

        CHECK_TRUE(still.rings_);
        CHECK_TRUE(still.restart_server_);
        CHECK_TRUE(table.HandleToServe(ChannelId::WIFI).has_value());

        CHECK_TRUE(table.Add(Calling(ChannelId::WIFI, true, false)));

        CHECK_EQUAL(static_cast<size_t>(2), table.Channels().size());
        CHECK_EQUAL(static_cast<uint32_t>(0), *table.HandleToServe(ChannelId::WIFI));
        CHECK_EQUAL(static_cast<uint32_t>(1), *table.HandleToCall(ChannelId::WIFI));
    }

    TEST(GrantTableTests, AddingTheSameDeviceAgainKeepsItsHandle)
    {
        GrantTable table;

        CHECK_TRUE(table.Add(DeviceAt(2)));
        CHECK_TRUE(table.Add(DeviceAt(3)));
        CHECK_TRUE(table.Add(DeviceAt(2)));

        CHECK_EQUAL(static_cast<size_t>(2), table.Devices().size());
        CHECK_EQUAL(static_cast<uint32_t>(0), *table.HandleOf(DeviceAt(2)));
        CHECK_EQUAL(static_cast<uint32_t>(1), *table.HandleOf(DeviceAt(3)));
        CHECK_EQUAL(static_cast<int>(DeviceAt(2)), static_cast<int>(*table.Device(0)));
        CHECK_EQUAL(static_cast<int>(DeviceAt(3)), static_cast<int>(*table.Device(1)));
        CHECK_TRUE(table.Add(DeviceAt(4)));
        CHECK_EQUAL(static_cast<size_t>(3), table.Devices().size());
    }

    TEST(GrantTableTests, ServeAndCallDoNotAnswerForTheOthersSide)
    {
        GrantTable table;

        table.Add(Serving(ChannelId::CONSOLE));
        table.Add(Calling(ChannelId::USB));

        CHECK_TRUE(table.HandleToServe(ChannelId::CONSOLE).has_value());
        CHECK_FALSE(table.HandleToCall(ChannelId::CONSOLE).has_value());
        CHECK_TRUE(table.HandleToCall(ChannelId::USB).has_value());
        CHECK_FALSE(table.HandleToServe(ChannelId::USB).has_value());
        CHECK_FALSE(table.HandleToServe(ChannelId::VIDEO).has_value());
        CHECK_FALSE(table.HandleToCall(ChannelId::VIDEO).has_value());
        CHECK_FALSE(table.HandleOf(DeviceAt(2)).has_value());
    }

    TEST(GrantTableTests, AHandleOnePastTheLastIsRefused)
    {
        GrantTable table;

        table.Add(Serving(ChannelId::CONSOLE));
        table.Add(Calling(ChannelId::USB));

        CHECK_TRUE(table.Channel(0).has_value());
        CHECK_TRUE(table.Channel(1).has_value());
        CHECK_FALSE(table.Channel(2).has_value());
        CHECK_FALSE(table.Channel(UINT32_MAX).has_value());

        table.Add(DeviceAt(1));

        CHECK_TRUE(table.Device(0).has_value());
        CHECK_FALSE(table.Device(1).has_value());
        CHECK_FALSE(table.Device(UINT32_MAX).has_value());
    }

    TEST(GrantTableTests, AsManyChannelsAsItHoldsFitAndOneMoreIsRefused)
    {
        GrantTable table;

        for (size_t i = 0; i < GrantTable::MAX_CHANNELS; i++)
        {
            CHECK_TRUE(table.Add(Serving(ChannelAt(static_cast<uint32_t>(100 + i)))));
        }

        CHECK_EQUAL(GrantTable::MAX_CHANNELS, table.Channels().size());
        CHECK_TRUE(table.Channel(static_cast<uint32_t>(GrantTable::MAX_CHANNELS - 1)).has_value());
        CHECK_FALSE(table.Channel(static_cast<uint32_t>(GrantTable::MAX_CHANNELS)).has_value());

        CHECK_TRUE(table.Add(Serving(ChannelAt(100))));
        CHECK_EQUAL(GrantTable::MAX_CHANNELS, table.Channels().size());
        CHECK_EQUAL(static_cast<int>(ChannelAt(100)), static_cast<int>((*table.Channel(0)).channel_));

        CHECK_FALSE(table.Add(Serving(ChannelAt(500))));
        CHECK_FALSE(table.Add(Calling(ChannelAt(500))));
        CHECK_FALSE(table.Add(Serving(ChannelId::CONSOLE)));
        CHECK_EQUAL(GrantTable::MAX_CHANNELS, table.Channels().size());
        CHECK_FALSE(table.Channel(static_cast<uint32_t>(GrantTable::MAX_CHANNELS)).has_value());
    }

    TEST(GrantTableTests, AsManyDevicesAsItHoldsFitAndOneMoreIsRefused)
    {
        GrantTable table;

        for (size_t i = 0; i < GrantTable::MAX_DEVICES; i++)
        {
            CHECK_TRUE(table.Add(DeviceAt(static_cast<uint32_t>(100 + i))));
        }

        CHECK_EQUAL(GrantTable::MAX_DEVICES, table.Devices().size());
        CHECK_FALSE(table.Add(DeviceAt(999)));
        CHECK_EQUAL(GrantTable::MAX_DEVICES, table.Devices().size());

        CHECK_TRUE(table.Add(DeviceAt(100)));
        CHECK_EQUAL(GrantTable::MAX_DEVICES, table.Devices().size());
        CHECK_EQUAL(static_cast<uint32_t>(0), *table.HandleOf(DeviceAt(100)));

        CHECK_TRUE(table.Device(0).has_value());
        CHECK_FALSE(table.Device(static_cast<uint32_t>(GrantTable::MAX_DEVICES)).has_value());
    }

    TEST(GrantTableTests, AHandleMeansNothingInAnothersTable)
    {
        const GrantTable first = GrantTable::Of(Serving(ChannelId::CONSOLE), Serving(ChannelId::USB), Serving(ChannelId::SD_CARD));
        const GrantTable second = GrantTable::Of(Serving(ChannelId::USB), Serving(ChannelId::CONSOLE), Serving(ChannelId::SD_CARD));

        CHECK_EQUAL(static_cast<int>(ChannelId::CONSOLE), static_cast<int>((*first.Channel(0)).channel_));
        CHECK_EQUAL(static_cast<int>(ChannelId::USB), static_cast<int>((*second.Channel(0)).channel_));
        CHECK_TRUE(static_cast<int>((*first.Channel(1)).channel_) != static_cast<int>((*second.Channel(1)).channel_));
        CHECK_TRUE((*first.Channel(0)) != (*second.Channel(0)));
        CHECK_TRUE(first.HandleToServe(ChannelId::CONSOLE).has_value());
        CHECK_TRUE(second.HandleToServe(ChannelId::CONSOLE).has_value());
        CHECK_FALSE(*first.HandleToServe(ChannelId::CONSOLE) == *second.HandleToServe(ChannelId::CONSOLE));
        CHECK_EQUAL(static_cast<int>(ChannelId::SD_CARD), static_cast<int>((*first.Channel(2)).channel_));
    }

    TEST(GrantTableTests, CoversWhatItServesAndHasOpen)
    {
        GrantTable table;

        table.Add(Serving(ChannelId::CONSOLE));
        table.Add(Serving(ChannelId::SD_CARD));
        table.Add(Calling(ChannelId::USB));
        table.Add(DeviceAt(1));
        table.Add(DeviceAt(2));

        CHECK_TRUE(table.Covers(ChannelSet(), UserDeviceSet()));
        CHECK_TRUE(table.Covers(Only(ChannelId::CONSOLE), UserDeviceSet()));
        CHECK_TRUE(table.Covers(ChannelSet(), DeviceOnly(1)));
        CHECK_TRUE(table.Covers(Only(ChannelId::CONSOLE) | Only(ChannelId::SD_CARD), DeviceOnly(1) | DeviceOnly(2)));
        CHECK_FALSE(table.Covers(Only(ChannelId::CONSOLE) | Only(ChannelId::VIDEO), UserDeviceSet()));
        CHECK_FALSE(table.Covers(Only(ChannelId::CONSOLE), DeviceOnly(1) | DeviceOnly(3)));
        CHECK_FALSE(table.Covers(Only(ChannelId::USB), UserDeviceSet()));
        CHECK_FALSE(table.Covers(Only(ChannelId::CONSOLE) | Only(ChannelId::USB), DeviceOnly(1)));
    }

    TEST(GrantTableTests, RingsNeedTheGrantsRingsAndAChannelThatHasThem)
    {
        const ChannelId nic = *FindOrAddChannel("grants-nic");

        CHECK_FALSE(MayUseRings(ChannelGrant{nic, false, true, false})); //  nobody has served it, so it has no shape
        SetChannelShape(nic, PACKET_RINGS);
        CHECK_TRUE(MayUseRings(ChannelGrant{nic, true, true, false}));
        CHECK_TRUE(MayUseRings(ChannelGrant{ChannelId::WIFI, true, true, false}));
        CHECK_TRUE(MayUseRings(ChannelGrant{ChannelId::WIFI, true, true, true}));
        CHECK_FALSE(MayUseRings(ChannelGrant{ChannelId::WIFI, true, false, false}));
        CHECK_FALSE(MayUseRings(ChannelGrant{ChannelId::USB, true, true, false}));
        CHECK_FALSE(MayUseRings(ChannelGrant{ChannelId::CONSOLE, true, true, false}));
        CHECK_FALSE(MayUseRings(ChannelGrant{ChannelId::NONE, true, true, false}));

        const GrantTable table = GrantTable::Of(ChannelGrant{nic, false, true, true});

        CHECK_TRUE((*table.Channel(0)).rings_);
        CHECK_TRUE(MayUseRings(*table.Channel(0)));
    }

    TEST(SystemGroupTests, EveryGroupHasADistinctNameThatFindsItAgain)
    {
        for (uint32_t group = 0; group < GROUP_IDS; group++)
        {
            const SystemGroup id = static_cast<SystemGroup>(group);
            const minstd::string_view name = SystemGroupName(id);

            CHECK_TRUE(name.size() > 0);

            const minstd::optional<SystemGroup> found = FindSystemGroup(name);

            CHECK_TRUE(found.has_value());

            if (found.has_value())
            {
                CHECK_EQUAL(static_cast<int>(group), static_cast<int>(*found));
            }

            for (uint32_t other = group + 1; other < GROUP_IDS; other++)
            {
                CHECK_TRUE(SystemGroupName(static_cast<SystemGroup>(other)) != name);
            }
        }
    }

    TEST(SystemGroupTests, UnknownNamesAndPrefixesFindNoGroup)
    {
        CHECK_FALSE(FindSystemGroup("control").has_value());
        CHECK_FALSE(FindSystemGroup("run").has_value());
        CHECK_FALSE(FindSystemGroup("").has_value());
        CHECK_FALSE(FindSystemGroup("powe").has_value());
        CHECK_FALSE(FindSystemGroup("prog").has_value());
        CHECK_FALSE(FindSystemGroup("up").has_value());
        CHECK_FALSE(FindSystemGroup("net").has_value());
        CHECK_FALSE(FindSystemGroup("module").has_value());
        CHECK_FALSE(FindSystemGroup("console").has_value());
        CHECK_FALSE(FindSystemGroup("inspec").has_value());
        CHECK_FALSE(FindSystemGroup("POWER").has_value());
        CHECK_FALSE(FindSystemGroup("power ").has_value());

        CHECK_TRUE(FindSystemGroup("power").has_value());
        CHECK_TRUE(FindSystemGroup("console-input").has_value());
    }

    TEST(SystemGroupTests, EveryOperationHasItsGroup)
    {
        const struct OperationAndGroup
        {
            uint32_t operation;
            SystemGroup group;
        } table[] = {
            {static_cast<uint32_t>(MANAGEMENT_HALT), SystemGroup::POWER},
            {static_cast<uint32_t>(MANAGEMENT_REBOOT), SystemGroup::POWER},
            {static_cast<uint32_t>(MANAGEMENT_SWAP_PROGRAM), SystemGroup::PROGRAMS},
            {static_cast<uint32_t>(MANAGEMENT_PROGRAM), SystemGroup::PROGRAMS},
            {static_cast<uint32_t>(MANAGEMENT_LOAD_PROGRAM), SystemGroup::PROGRAMS},
            {static_cast<uint32_t>(MANAGEMENT_UPDATE_HYPERVISOR), SystemGroup::UPDATE},
            {static_cast<uint32_t>(MANAGEMENT_CONFIGURE_NETWORK), SystemGroup::NETWORK},
            {static_cast<uint32_t>(MANAGEMENT_TRACE_NETWORK), SystemGroup::NETWORK},
            {static_cast<uint32_t>(MANAGEMENT_WIFI), SystemGroup::NETWORK},
            {static_cast<uint32_t>(MANAGEMENT_START_COMMAND), SystemGroup::MODULES},
            {static_cast<uint32_t>(MANAGEMENT_COMMAND_RUNNING), SystemGroup::MODULES}};

        for (const OperationAndGroup &entry : table)
        {
            const minstd::optional<SystemGroup> group = GroupOfOperation(entry.operation);

            CHECK_TRUE(group.has_value());

            if (group.has_value())
            {
                CHECK_EQUAL(static_cast<int>(entry.group), static_cast<int>(*group));
            }
        }

        for (uint32_t operation = 1; operation <= 11; operation++)
        {
            CHECK_TRUE(GroupOfOperation(operation).has_value());
        }

        CHECK_FALSE(GroupOfOperation(0).has_value());

        for (uint32_t operation = 12; operation <= 64; operation++)
        {
            CHECK_FALSE(GroupOfOperation(operation).has_value());
        }

        CHECK_FALSE(GroupOfOperation(UINT32_MAX).has_value());
    }

    TEST(SystemGroupTests, ManagementGroupsLeaveOutInspectAndConsoleInput)
    {
        CHECK_FALSE(MANAGEMENT_GROUPS.Empty());
        CHECK_TRUE(MANAGEMENT_GROUPS.Contains(SystemGroup::POWER));
        CHECK_TRUE(MANAGEMENT_GROUPS.Contains(SystemGroup::PROGRAMS));
        CHECK_TRUE(MANAGEMENT_GROUPS.Contains(SystemGroup::UPDATE));
        CHECK_TRUE(MANAGEMENT_GROUPS.Contains(SystemGroup::NETWORK));
        CHECK_TRUE(MANAGEMENT_GROUPS.Contains(SystemGroup::MODULES));
        CHECK_FALSE(MANAGEMENT_GROUPS.Contains(SystemGroup::INSPECT));
        CHECK_FALSE(MANAGEMENT_GROUPS.Contains(SystemGroup::CONSOLE_INPUT));
        CHECK_FALSE(MANAGEMENT_GROUPS.Contains(SystemGroup::COUNT));
    }

    TEST(SystemGroupTests, EveryManagementGroupHasAnOperation)
    {
        CHECK_TRUE(MANAGEMENT_GROUPS.ForEach([](SystemGroup group)
                                             {
                                                 for (uint32_t operation = 1; operation <= 11; operation++)
                                                 {
                                                     const minstd::optional<SystemGroup> found = GroupOfOperation(operation);

                                                     if (found.has_value() && (static_cast<int>(*found) == static_cast<int>(group)))
                                                     {
                                                         return true;
                                                     }
                                                 }

                                                 return false;
                                             }));
    }
}
