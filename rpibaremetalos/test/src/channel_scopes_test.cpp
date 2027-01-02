// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "task/channel_scopes.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <string_view>

#include "uapi/filesystem.h"
#include "uapi/program_record.h"

#include "record_builder.h"

namespace
{
    const char OTHER_CHANNEL[] = "network";
    const char OTHER_ATTRIBUTE[] = "connect";

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChannelScopesTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChannelScopesTests, IsKernelsAttributeNamesOnlyTheKernelsOwn)
    {
        CHECK_TRUE(IsKernelsAttribute(minstd::string_view(PROGRAM_ATTRIBUTE_RINGS)));
        CHECK_TRUE(IsKernelsAttribute(minstd::string_view(PROGRAM_ATTRIBUTE_RESTART_SERVER)));

        CHECK_FALSE(IsKernelsAttribute(minstd::string_view(FILESYSTEM_SCOPE_READ)));
        CHECK_FALSE(IsKernelsAttribute(minstd::string_view(FILESYSTEM_SCOPE_SYSTEM_FILES)));
        CHECK_FALSE(IsKernelsAttribute(minstd::string_view("ring")));
        CHECK_FALSE(IsKernelsAttribute(minstd::string_view("rings ")));
        CHECK_FALSE(IsKernelsAttribute(minstd::string_view("restart")));
        CHECK_FALSE(IsKernelsAttribute(minstd::string_view()));
    }

    TEST(ChannelScopesTests, IsListOfAttributesAcceptsNamesApartByOneSpace)
    {
        CHECK_TRUE(IsListOfAttributes(minstd::string_view("read")));
        CHECK_TRUE(IsListOfAttributes(minstd::string_view("read write path")));
        CHECK_TRUE(IsListOfAttributes(minstd::string_view(FILESYSTEM_UNDERSTANDS)));
        CHECK_TRUE(IsListOfAttributes(minstd::string_view("abcdefghijklmno")));  //  one below the name's length
    }

    TEST(ChannelScopesTests, IsListOfAttributesRefusesAnythingThatIsNotOnlyNames)
    {
        CHECK_FALSE(IsListOfAttributes(minstd::string_view()));
        CHECK_FALSE(IsListOfAttributes(minstd::string_view(" ")));
        CHECK_FALSE(IsListOfAttributes(minstd::string_view(" read")));
        CHECK_FALSE(IsListOfAttributes(minstd::string_view("read ")));
        CHECK_FALSE(IsListOfAttributes(minstd::string_view("read  write")));
        CHECK_FALSE(IsListOfAttributes(minstd::string_view("abcdefghijklmnop")));  //  PROGRAM_ATTRIBUTE_NAME_LENGTH characters
        CHECK_FALSE(IsListOfAttributes(minstd::string_view(PROGRAM_ATTRIBUTE_RINGS)));
        CHECK_FALSE(IsListOfAttributes(minstd::string_view("read " PROGRAM_ATTRIBUTE_RESTART_SERVER)));

        //  The same list without the kernel's name is a good one.

        CHECK_TRUE(IsListOfAttributes(minstd::string_view("read write")));
    }

    TEST(ChannelScopesTests, UnderstoodByServerReturnsTheTextOfTheChannelItServes)
    {
        RecordBuilder serves;
        serves.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_FILESYSTEM);
        serves.Attribute(PROGRAM_ATTRIBUTE_UNDERSTANDS, minstd::string_view("read write path"));

        CHECK_TRUE(UnderstoodByServer(serves.Entries(), CHANNEL_NAME_FILESYSTEM) == minstd::string_view("read write path"));

        RecordBuilder another;
        another.Entry(PROGRAM_ENTRY_SERVE, OTHER_CHANNEL);
        another.Attribute(PROGRAM_ATTRIBUTE_UNDERSTANDS, minstd::string_view(OTHER_ATTRIBUTE));

        CHECK_TRUE(UnderstoodByServer(another.Entries(), OTHER_CHANNEL) == minstd::string_view(OTHER_ATTRIBUTE));
    }

    TEST(ChannelScopesTests, UnderstoodByServerFindsNothingWhereThereIsNoSuchAttribute)
    {
        RecordBuilder serves_another;
        serves_another.Entry(PROGRAM_ENTRY_SERVE, OTHER_CHANNEL);
        serves_another.Attribute(PROGRAM_ATTRIBUTE_UNDERSTANDS, minstd::string_view(OTHER_ATTRIBUTE));

        RecordBuilder without_it;
        without_it.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_FILESYSTEM);
        without_it.Attribute("name");

        RecordBuilder channel_line;
        channel_line.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        channel_line.Attribute(FILESYSTEM_SCOPE_READ);

        RecordBuilder empty;

        CHECK_TRUE(UnderstoodByServer(serves_another.Entries(), CHANNEL_NAME_FILESYSTEM).empty());
        CHECK_TRUE(UnderstoodByServer(without_it.Entries(), CHANNEL_NAME_FILESYSTEM).empty());
        CHECK_TRUE(UnderstoodByServer(channel_line.Entries(), CHANNEL_NAME_FILESYSTEM).empty());
        CHECK_TRUE(UnderstoodByServer(empty.Entries(), CHANNEL_NAME_FILESYSTEM).empty());

        //  The record of the server that serves it gives the text.

        RecordBuilder serves;
        serves.Entry(PROGRAM_ENTRY_SERVE, CHANNEL_NAME_FILESYSTEM);
        serves.Attribute(PROGRAM_ATTRIBUTE_UNDERSTANDS, minstd::string_view("read"));

        CHECK_TRUE(UnderstoodByServer(serves.Entries(), CHANNEL_NAME_FILESYSTEM) == minstd::string_view("read"));
    }

    TEST(ChannelScopesTests, UnderstoodByTakesEveryAttributeOfTheChannel)
    {
        RecordBuilder record;
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        record.Attribute(FILESYSTEM_SCOPE_READ);
        record.Attribute(FILESYSTEM_SCOPE_WRITE);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        record.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{1});

        const ChannelScopes scopes(record.Entries(), CHANNEL_NAME_FILESYSTEM);

        CHECK_TRUE(scopes.UnderstoodBy(minstd::string_view(FILESYSTEM_UNDERSTANDS)));
        CHECK_TRUE(scopes.UnderstoodBy(minstd::string_view("volume open-files read write path")));
        CHECK_FALSE(scopes.UnderstoodBy(minstd::string_view("read")));
    }

    TEST(ChannelScopesTests, UnderstoodByRefusesAnAttributeTheListDoesNotHave)
    {
        RecordBuilder record;
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        record.Attribute(FILESYSTEM_SCOPE_READ);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        const ChannelScopes scopes(record.Entries(), CHANNEL_NAME_FILESYSTEM);

        CHECK_FALSE(scopes.UnderstoodBy(minstd::string_view("read")));
        CHECK_FALSE(scopes.UnderstoodBy(minstd::string_view("volume read write")));

        CHECK_TRUE(scopes.UnderstoodBy(minstd::string_view("read path")));
    }

    TEST(ChannelScopesTests, UnderstoodByComparesNamesWhole)
    {
        RecordBuilder record;
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        record.Attribute(FILESYSTEM_SCOPE_READ);

        const ChannelScopes scopes(record.Entries(), CHANNEL_NAME_FILESYSTEM);

        CHECK_FALSE(scopes.UnderstoodBy(minstd::string_view("readonly")));
        CHECK_FALSE(scopes.UnderstoodBy(minstd::string_view("aread")));
        CHECK_FALSE(scopes.UnderstoodBy(minstd::string_view("re ad")));

        CHECK_TRUE(scopes.UnderstoodBy(minstd::string_view("read only")));
    }

    TEST(ChannelScopesTests, UnderstoodByIgnoresTheKernelsAttributes)
    {
        RecordBuilder only_kernels;
        only_kernels.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        only_kernels.Attribute(PROGRAM_ATTRIBUTE_RINGS);
        only_kernels.Attribute(PROGRAM_ATTRIBUTE_RESTART_SERVER);

        RecordBuilder with_one_of_its_own;
        with_one_of_its_own.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        with_one_of_its_own.Attribute(PROGRAM_ATTRIBUTE_RINGS);
        with_one_of_its_own.Attribute(FILESYSTEM_SCOPE_READ);

        const ChannelScopes none(only_kernels.Entries(), CHANNEL_NAME_FILESYSTEM);
        const ChannelScopes one(with_one_of_its_own.Entries(), CHANNEL_NAME_FILESYSTEM);

        CHECK_TRUE(none.UnderstoodBy(minstd::string_view()));
        CHECK_TRUE(none.UnderstoodBy(minstd::string_view("read")));
        CHECK_TRUE(one.UnderstoodBy(minstd::string_view("read")));
        CHECK_FALSE(one.UnderstoodBy(minstd::string_view()));
    }

    TEST(ChannelScopesTests, UnderstoodByAcceptsAnEmptyListWhenTheChannelHasNoLines)
    {
        RecordBuilder another_channel;
        another_channel.Entry(PROGRAM_ENTRY_CHANNEL, OTHER_CHANNEL);
        another_channel.Attribute(OTHER_ATTRIBUTE);

        RecordBuilder device;
        device.Entry(PROGRAM_ENTRY_DEVICE, "sdcard");

        RecordBuilder empty;

        const ChannelScopes other(another_channel.Entries(), CHANNEL_NAME_FILESYSTEM);
        const ChannelScopes without(device.Entries(), CHANNEL_NAME_FILESYSTEM);
        const ChannelScopes none(empty.Entries(), CHANNEL_NAME_FILESYSTEM);

        CHECK_TRUE(other.UnderstoodBy(minstd::string_view()));
        CHECK_TRUE(without.UnderstoodBy(minstd::string_view()));
        CHECK_TRUE(none.UnderstoodBy(minstd::string_view()));

        //  The same line is not understood by an empty list for its own channel.

        const ChannelScopes mine(another_channel.Entries(), OTHER_CHANNEL);

        CHECK_FALSE(mine.UnderstoodBy(minstd::string_view()));
    }

    TEST(ChannelScopesTests, CopyToWritesTheChannelsLinesWithTheirAttributes)
    {
        RecordBuilder record;
        record.Entry(PROGRAM_ENTRY_DEVICE, "sdcard");
        record.Entry(PROGRAM_ENTRY_CHANNEL, OTHER_CHANNEL);
        record.Attribute(OTHER_ATTRIBUTE);
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        record.Attribute(FILESYSTEM_SCOPE_READ);
        record.Attribute(PROGRAM_ATTRIBUTE_RINGS);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        record.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{2});
        record.Attribute(PROGRAM_ATTRIBUTE_RESTART_SERVER);
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        record.Attribute(FILESYSTEM_SCOPE_WRITE);
        record.Entry(PROGRAM_ENTRY_CHANNEL, OTHER_CHANNEL);
        record.Attribute("call");

        RecordBuilder expected;
        expected.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        expected.Attribute(FILESYSTEM_SCOPE_READ);
        expected.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        expected.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{2});
        expected.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        expected.Attribute(FILESYSTEM_SCOPE_WRITE);

        uint8_t buffer[256] = {};

        const size_t written = ChannelScopes(record.Entries(), CHANNEL_NAME_FILESYSTEM).CopyTo(minstd::byte_region(buffer, sizeof(buffer)));

        CHECK_EQUAL(expected.EntriesSize(), written);
        CHECK_TRUE(minstd::equal_bytes(minstd::byte_view(buffer, written), expected.Entries()));

        ProgramRecordEntry first;
        memcpy(&first, buffer, sizeof(first));

        CHECK_EQUAL(static_cast<uint16_t>(sizeof(ProgramRecordEntry) + 3 * sizeof(ProgramRecordAttribute) + 5 + sizeof(uint64_t)), first.length_);
        CHECK_EQUAL(static_cast<int>(PROGRAM_ENTRY_CHANNEL), static_cast<int>(first.type_));
        CHECK_TRUE(minstd::string_view(first.name_) == minstd::string_view(CHANNEL_NAME_FILESYSTEM));
    }

    TEST(ChannelScopesTests, CopyToSaysHowMuchItNeedsAndWritesNothingIfThereIsTooLittle)
    {
        RecordBuilder record;
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        record.Attribute(FILESYSTEM_SCOPE_READ);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        RecordBuilder expected;
        expected.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
        expected.Attribute(FILESYSTEM_SCOPE_READ);
        expected.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        uint8_t room[256] = {};
        const ChannelScopes scopes(record.Entries(), CHANNEL_NAME_FILESYSTEM);
        const size_t needed = scopes.CopyTo(minstd::byte_region(room, sizeof(room)));

        CHECK_EQUAL(expected.EntriesSize(), needed);

        uint8_t one_byte_short[256];
        memset(one_byte_short, 0xA5, sizeof(one_byte_short));

        CHECK_EQUAL(needed, scopes.CopyTo(minstd::byte_region(one_byte_short, needed - 1)));
        CHECK_TRUE(one_byte_short[0] == 0xA5);
        CHECK_TRUE(one_byte_short[needed - 1] == 0xA5);

        uint8_t exact[256];
        memset(exact, 0xA5, sizeof(exact));

        CHECK_EQUAL(needed, scopes.CopyTo(minstd::byte_region(exact, needed)));
        CHECK_TRUE(minstd::equal_bytes(minstd::byte_view(exact, needed), expected.Entries()));
    }

    TEST(ChannelScopesTests, CopyToWritesNothingWhenTheChannelHasNoLines)
    {
        RecordBuilder another_channel;
        another_channel.Entry(PROGRAM_ENTRY_CHANNEL, OTHER_CHANNEL);
        another_channel.Attribute(OTHER_ATTRIBUTE);

        RecordBuilder empty;

        uint8_t buffer[64];

        memset(buffer, 0xA5, sizeof(buffer));
        CHECK_EQUAL(static_cast<size_t>(0), ChannelScopes(another_channel.Entries(), CHANNEL_NAME_FILESYSTEM).CopyTo(minstd::byte_region(buffer, sizeof(buffer))));
        CHECK_TRUE(buffer[0] == 0xA5);

        memset(buffer, 0xA5, sizeof(buffer));
        CHECK_EQUAL(static_cast<size_t>(0), ChannelScopes(empty.Entries(), CHANNEL_NAME_FILESYSTEM).CopyTo(minstd::byte_region(buffer, sizeof(buffer))));
        CHECK_TRUE(buffer[0] == 0xA5);
    }
} // namespace
