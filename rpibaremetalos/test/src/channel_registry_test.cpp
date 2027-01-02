// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <stdint.h>

#include "task/channel_registry.h"

namespace
{
    //  Names of this test's own: the registry is one for the whole run, so no test may use another's.

    constexpr char FIRST_NAME[] = "reg-first";
    constexpr char SECOND_NAME[] = "reg-second";
    constexpr char SHAPE_NAME[] = "reg-shape";
    constexpr char ONCE_NAME[] = "reg-once";
    constexpr char UNKNOWN_NAME[] = "reg-unknown";

    constexpr uint32_t TEST_DATA_SIZE = 4096;

    //  Ids for a set of its own: a set never asks the registry about them.

    constexpr ChannelId LOW = static_cast<ChannelId>(0);
    constexpr ChannelId MIDDLE = static_cast<ChannelId>(4);
    constexpr ChannelId HIGH = static_cast<ChannelId>(8);

    template <typename T>
    bool Present(const minstd::optional<T> &value)
    {
        return value ? true : false;
    }

    minstd::string_view Named(const char *name)
    {
        return minstd::string_view(name);
    }

    uint32_t IdsOf(const ChannelSet &set, uint32_t *into)
    {
        uint32_t count = 0;

        set.ForEach([&into, &count](ChannelId id)
        {
            into[count] = static_cast<uint32_t>(id);
            count++;

            return true;
        });

        return count;
    }

    uint32_t CountOf(const ChannelSet &set)
    {
        uint32_t count = 0;

        set.ForEach([&count](ChannelId)
        {
            count++;

            return true;
        });

        return count;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelSetTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelSetTests, IdsComeOutOfASetInTheirOrderWhateverTheOrderTheyWereAdded)
    {
        uint32_t ids[3] = {};

        const uint32_t low = static_cast<uint32_t>(LOW);
        const uint32_t middle = static_cast<uint32_t>(MIDDLE);
        const uint32_t high = static_cast<uint32_t>(HIGH);

        CHECK_EQUAL(3u, IdsOf(ChannelSet(LOW, MIDDLE, HIGH), ids));
        CHECK_EQUAL(low, ids[0]);
        CHECK_EQUAL(middle, ids[1]);
        CHECK_EQUAL(high, ids[2]);

        CHECK_EQUAL(3u, IdsOf(ChannelSet(HIGH, LOW, MIDDLE), ids));
        CHECK_EQUAL(low, ids[0]);
        CHECK_EQUAL(middle, ids[1]);
        CHECK_EQUAL(high, ids[2]);

        CHECK_EQUAL(3u, IdsOf(ChannelSet(MIDDLE, HIGH, LOW), ids));
        CHECK_EQUAL(low, ids[0]);
        CHECK_EQUAL(middle, ids[1]);
        CHECK_EQUAL(high, ids[2]);

        //  One of them on its own, and none at all.

        CHECK_EQUAL(1u, IdsOf(ChannelSet(MIDDLE), ids));
        CHECK_EQUAL(middle, ids[0]);

        CHECK_EQUAL(0u, IdsOf(ChannelSet(), ids));
        CHECK_TRUE(ChannelSet().Empty());
    }

    TEST(ChannelSetTests, TheSameIdIsOnlyOnce)
    {
        uint32_t ids[3] = {};

        ChannelSet set;

        CHECK_TRUE(set.Empty());

        set.Add(LOW);
        set.Add(MIDDLE);
        set.Add(LOW);
        set.Add(HIGH);
        set.Add(LOW);

        CHECK_FALSE(set.Empty());
        CHECK_EQUAL(3u, IdsOf(set, ids));
        CHECK_TRUE(set.Contains(LOW));
        CHECK_TRUE(set.Contains(MIDDLE));
        CHECK_TRUE(set.Contains(HIGH));
        CHECK_FALSE(set.Contains(static_cast<ChannelId>(1)));
    }

    TEST(ChannelSetTests, ASetHoldsWhatAnotherSetHolds)
    {
        const ChannelSet both{LOW, MIDDLE, HIGH};

        CHECK_TRUE(both.Contains(ChannelSet()));
        CHECK_TRUE(both.Contains(ChannelSet(LOW)));
        CHECK_TRUE(both.Contains(ChannelSet(LOW, HIGH)));
        CHECK_TRUE(both.Contains(both));

        CHECK_FALSE(ChannelSet(LOW).Contains(both));
        CHECK_FALSE(ChannelSet(LOW).Contains(ChannelSet(LOW, MIDDLE)));
    }

    TEST(ChannelSetTests, UnionHoldsEveryIdOfBoth)
    {
        uint32_t ids[4] = {};

        const ChannelSet joined = ChannelSet(MIDDLE, LOW) | ChannelSet(HIGH, LOW);

        CHECK_EQUAL(3u, IdsOf(joined, ids));
        CHECK_EQUAL(static_cast<uint32_t>(LOW), ids[0]);
        CHECK_EQUAL(static_cast<uint32_t>(MIDDLE), ids[1]);
        CHECK_EQUAL(static_cast<uint32_t>(HIGH), ids[2]);

        CHECK_TRUE((ChannelSet(LOW) | ChannelSet()) == ChannelSet(LOW));
        CHECK_TRUE((ChannelSet() | ChannelSet()).Empty());
        CHECK_TRUE((ChannelSet(HIGH, LOW) | ChannelSet(MIDDLE)) == ChannelSet(LOW, MIDDLE, HIGH));
    }

    TEST(ChannelSetTests, SetsOfTheSameIdsAreTheSameWhateverTheirOrder)
    {
        CHECK_TRUE(ChannelSet(LOW, MIDDLE) == ChannelSet(MIDDLE, LOW));
        CHECK_TRUE(ChannelSet(LOW) == ChannelSet(LOW));
        CHECK_TRUE(ChannelSet() == ChannelSet());

        CHECK_FALSE(ChannelSet(LOW) == ChannelSet(MIDDLE));
        CHECK_FALSE(ChannelSet(LOW, MIDDLE) == ChannelSet(LOW));
        CHECK_FALSE(ChannelSet(LOW, MIDDLE) == ChannelSet(LOW, HIGH));
    }

    TEST(ChannelSetTests, MoreThanTheMostAreLeftOut)
    {
        const uint32_t most = static_cast<uint32_t>(PROGRAM_MAX_CHANNELS);

        ChannelSet set;

        for (uint32_t id = 0; id <= most; id++)
        {
            set.Add(static_cast<ChannelId>(id));
        }

        CHECK_EQUAL(most, CountOf(set));
        CHECK_TRUE(set.Contains(static_cast<ChannelId>(0)));
        CHECK_TRUE(set.Contains(static_cast<ChannelId>(most - 1)));
        CHECK_FALSE(set.Contains(static_cast<ChannelId>(most)));      //  the one too many

        //  What is in already is still found, and a full set takes nothing more.

        set.Add(static_cast<ChannelId>(0));
        CHECK_EQUAL(most, CountOf(set));

        const ChannelSet over{static_cast<ChannelId>(most)};

        CHECK_FALSE(set.Contains(over));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelRegistryTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelRegistryTests, EveryChannelOfTheSystemIsFoundByName)
    {
        for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
        {
            const auto found = FindChannel(channel.name_);

            CHECK_TRUE(Present(found));

            if (found)
            {
                CHECK_EQUAL(static_cast<uint32_t>(channel.id_), static_cast<uint32_t>(*found));
            }

            CHECK_TRUE(IsSystemChannel(channel.id_));
            CHECK_TRUE(ChannelName(channel.id_) == channel.name_);

            const auto shape = ShapeOfChannel(channel.id_);

            CHECK_TRUE(Present(shape));

            if (shape)
            {
                CHECK_TRUE(*shape == channel.shape_);
            }

            CHECK_EQUAL(static_cast<uint32_t>(channel.shape_.data_size_), static_cast<uint32_t>(ChannelDataSize(channel.id_)));
            CHECK_TRUE(IsChannelDataSize(ChannelDataSize(channel.id_)));
            CHECK_TRUE(HasPacketRings(channel.id_) == channel.shape_.packet_rings_);
        }

        CHECK_TRUE(static_cast<uint32_t>(ChannelId::SYSTEM_COUNT) <= ChannelCount());
    }

    TEST(ChannelRegistryTests, ANameThatIsNoChannelIsNotFoundAndAddsNothing)
    {
        const uint32_t count_before = ChannelCount();

        CHECK_FALSE(Present(FindChannel(Named(UNKNOWN_NAME))));
        CHECK_EQUAL(count_before, ChannelCount());

        //  An id above every channel there is: no name, and no shape.

        const ChannelId absent = static_cast<ChannelId>(ChannelCount() + 1);

        CHECK_EQUAL(0u, ChannelName(absent).length());
        CHECK_FALSE(Present(ShapeOfChannel(absent)));
        CHECK_EQUAL(0u, static_cast<uint32_t>(ChannelDataSize(absent)));
        CHECK_FALSE(HasPacketRings(absent));
    }

    TEST(ChannelRegistryTests, ANameOfAChannelOfTheSystemIsNotAddedAgain)
    {
        const uint32_t count_before = ChannelCount();

        for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
        {
            const auto found = FindOrAddChannel(channel.name_);

            CHECK_TRUE(Present(found));

            if (found)
            {
                CHECK_EQUAL(static_cast<uint32_t>(channel.id_), static_cast<uint32_t>(*found));
            }
        }

        CHECK_EQUAL(count_before, ChannelCount());
    }

    TEST(ChannelRegistryTests, ANewNameIsGivenAnIdOfItsOwn)
    {
        const uint32_t count_before = ChannelCount();

        const auto first = FindOrAddChannel(Named(FIRST_NAME));

        CHECK_TRUE(Present(first));

        if (first)
        {
            CHECK_TRUE(static_cast<uint32_t>(*first) >= static_cast<uint32_t>(ChannelId::SYSTEM_COUNT));
            CHECK_TRUE(static_cast<uint32_t>(*first) < ChannelCount());
            CHECK_FALSE(IsSystemChannel(*first));
            CHECK_TRUE(ChannelName(*first) == Named(FIRST_NAME));
        }

        CHECK_EQUAL(count_before + 1, ChannelCount());

        //  The same name again gives the same id, and FindChannel finds it without adding anything.

        const auto again = FindOrAddChannel(Named(FIRST_NAME));
        const auto found = FindChannel(Named(FIRST_NAME));

        CHECK_TRUE(Present(again));
        CHECK_TRUE(Present(found));

        if (first && again && found)
        {
            CHECK_EQUAL(static_cast<uint32_t>(*first), static_cast<uint32_t>(*again));
            CHECK_EQUAL(static_cast<uint32_t>(*first), static_cast<uint32_t>(*found));
        }

        CHECK_EQUAL(count_before + 1, ChannelCount());

        //  Another name is another id, and one more channel.

        const auto second = FindOrAddChannel(Named(SECOND_NAME));

        CHECK_TRUE(Present(second));

        if (first && second)
        {
            CHECK_TRUE(static_cast<uint32_t>(*second) != static_cast<uint32_t>(*first));
            CHECK_TRUE(static_cast<uint32_t>(*second) < ChannelCount());
        }

        CHECK_EQUAL(count_before + 2, ChannelCount());
    }

    TEST(ChannelRegistryTests, AChannelThatIsNewlyNamedHasNoShapeUntilItIsGivenOne)
    {
        const auto added = FindOrAddChannel(Named(SHAPE_NAME));

        CHECK_TRUE(Present(added));

        if (!added)
        {
            FAIL("there was no memory for it");
        }

        const ChannelId id = *added;

        CHECK_FALSE(Present(ShapeOfChannel(id)));
        CHECK_EQUAL(0u, static_cast<uint32_t>(ChannelDataSize(id)));
        CHECK_FALSE(HasPacketRings(id));

        const ChannelShape given = {.data_size_ = TEST_DATA_SIZE, .packet_rings_ = true};

        SetChannelShape(id, given);

        const auto shape = ShapeOfChannel(id);

        CHECK_TRUE(Present(shape));

        if (shape)
        {
            CHECK_TRUE(*shape == given);
        }

        CHECK_EQUAL(TEST_DATA_SIZE, static_cast<uint32_t>(ChannelDataSize(id)));
        CHECK_TRUE(HasPacketRings(id));
    }

    TEST(ChannelRegistryTests, AShapeIsSetOnceAndStays)
    {
        const auto added = FindOrAddChannel(Named(ONCE_NAME));

        CHECK_TRUE(Present(added));

        if (!added)
        {
            FAIL("there was no memory for it");
        }

        const ChannelId id = *added;

        const ChannelShape first = {.data_size_ = TEST_DATA_SIZE, .packet_rings_ = false};
        const ChannelShape other = {.data_size_ = TEST_DATA_SIZE * 2, .packet_rings_ = true};

        SetChannelShape(id, first);
        SetChannelShape(id, other);

        const auto shape = ShapeOfChannel(id);

        CHECK_TRUE(Present(shape));

        if (shape)
        {
            CHECK_TRUE(*shape == first);
        }

        CHECK_EQUAL(TEST_DATA_SIZE, static_cast<uint32_t>(ChannelDataSize(id)));
        CHECK_FALSE(HasPacketRings(id));
    }

    TEST(ChannelRegistryTests, TheShapeOfAChannelOfTheSystemNeverChanges)
    {
        for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
        {
            SetChannelShape(channel.id_, {.data_size_ = channel.shape_.data_size_ * 2, .packet_rings_ = !channel.shape_.packet_rings_});

            const auto shape = ShapeOfChannel(channel.id_);

            CHECK_TRUE(shape && (*shape == channel.shape_));
        }
    }

    TEST(ChannelRegistryTests, TheIdThatIsNoChannelSaysNothing)
    {
        CHECK_EQUAL(0u, ChannelName(ChannelId::NONE).length());
        CHECK_FALSE(Present(ShapeOfChannel(ChannelId::NONE)));
        CHECK_EQUAL(0u, static_cast<uint32_t>(ChannelDataSize(ChannelId::NONE)));
        CHECK_FALSE(HasPacketRings(ChannelId::NONE));
    }
}
