// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/record_entries.h"

#include <stddef.h>
#include <string.h>

#include <bytes>
#include <string_view>

#include "task/channel_registry.h"
#include "uapi/management.h"
#include "uapi/program_record.h"
#include "uapi/user_devices.h"

#include "record_builder.h"

namespace
{
    using minstd::byte_view;
    using minstd::string_view;

    void Put16(uint8_t *at, uint32_t value)
    {
        at[0] = uint8_t(value);
        at[1] = uint8_t(value >> 8);
    }

    void PutNumber(uint8_t *at, uint64_t number)
    {
        for (size_t i = 0; i < 8; i++)
        {
            at[i] = uint8_t(number >> (8 * i));
        }
    }

    byte_view Text(string_view text)
    {
        return byte_view(reinterpret_cast<const uint8_t *>(text.data()), text.length());
    }

    //  Lays one attribute down in 'bytes' at the end of what is there, saying 'length' for its value however many bytes lie after the
    //      header: a test cuts the value's length wrong on purpose.

    size_t PutAttribute(uint8_t (&bytes)[128], size_t &size, string_view name, uint32_t type, byte_view value, uint32_t length)
    {
        const size_t at = size;

        memset(bytes + at, 0, sizeof(ProgramRecordAttribute));
        memcpy(bytes + at, name.data(), name.length());
        Put16(bytes + at + offsetof(ProgramRecordAttribute, value_type_), type);
        Put16(bytes + at + offsetof(ProgramRecordAttribute, value_length_), length);
        memcpy(bytes + at + sizeof(ProgramRecordAttribute), value.data(), value.length());

        size = at + sizeof(ProgramRecordAttribute) + value.length();

        return at;
    }

    void CheckAttributeRefused(string_view name, uint32_t type, byte_view value, uint32_t length)
    {
        uint8_t bytes[128] = {};
        size_t size = 0;

        PutAttribute(bytes, size, name, type, value, length);

        AttributeReader attributes(byte_view(bytes, size));

        CHECK_FALSE(attributes.Next());
        CHECK_TRUE(attributes.Done()); //  after a malformed one there is no next
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(RecordNameTests)
    {
        uint8_t field[PROGRAM_NAME_LENGTH] = {};
    };

    TEST_GROUP(AttributeReaderTests)
    {
    };

    TEST_GROUP(EntryReaderTests)
    {
        RecordBuilder builder;

        EntryReader::Result FirstEntry()
        {
            EntryReader reader(builder.Entries());

            CHECK_FALSE(reader.Done());

            return reader.Next();
        }
    };
#pragma GCC diagnostic pop

    TEST(RecordNameTests, ANameIsGivenBackAsItLies)
    {
        for (const string_view name : {string_view("n"), string_view("net"), string_view(DEVICE_NAME_BCM2835_RNG), string_view(SYSTEM_NAME_CONSOLE_INPUT)})
        {
            memset(field, 0, sizeof(field));
            memcpy(field, name.data(), name.length());

            const RecordNameResult name_result = RecordName(byte_view(field, sizeof(field)));

            CHECK_TRUE(name_result.has_value());
            CHECK_TRUE(*name_result == name);
        }
    }

    TEST(RecordNameTests, ANameWithoutItsEndIsRefused)
    {
        memset(field, 'a', sizeof(field));
        CHECK_FALSE(RecordName(byte_view(field, sizeof(field))));
    }

    TEST(RecordNameTests, BytesAfterANamesEndAreRefused)
    {
        memcpy(field, "net", 3);
        field[PROGRAM_NAME_LENGTH - 1] = 'x';

        CHECK_FALSE(RecordName(byte_view(field, sizeof(field))));
    }

    TEST(RecordNameTests, AnEmptyNameIsRefused)
    {
        memset(field, 0, sizeof(field));
        CHECK_FALSE(RecordName(byte_view(field, sizeof(field))));
    }

    TEST(RecordNameTests, ANameWithAControlCharacterIsRefused)
    {
        memcpy(field, "n\x01t", 3);
        CHECK_FALSE(RecordName(byte_view(field, sizeof(field))));
    }

    TEST(RecordNameTests, ANameOfTheFullLengthMinusOneIsAccepted)
    {
        constexpr char NAME[] = "abcdefghijklmnopqrstuvwxyz12345"; //  31 characters, filling the field but one

        static_assert(sizeof(NAME) == PROGRAM_NAME_LENGTH, "one short of the field");

        memcpy(field, NAME, sizeof(NAME));

        const RecordNameResult name_result = RecordName(byte_view(field, sizeof(field)));

        CHECK_TRUE(name_result.has_value());
        CHECK_EQUAL(PROGRAM_NAME_LENGTH - 1, name_result->length());
    }

    TEST(AttributeReaderTests, ValuesOfEachTypeComeBackAsBuilt)
    {
        uint8_t bytes[128] = {};
        uint8_t number[8] = {};
        size_t size = 0;

        PutNumber(number, 0x1234567890ULL); //  above 32 bits

        PutAttribute(bytes, size, "plain", PROGRAM_VALUE_NONE, byte_view(), 0);
        PutAttribute(bytes, size, "label", PROGRAM_VALUE_TEXT, Text("hello world"), 11);
        PutAttribute(bytes, size, "count", PROGRAM_VALUE_NUMBER, byte_view(number, sizeof(number)), sizeof(number));

        AttributeReader attributes(byte_view(bytes, size));

        const AttributeReader::Result first = attributes.Next();

        CHECK_TRUE(first.has_value());
        CHECK_TRUE(first->name_ == string_view("plain"));
        CHECK_EQUAL(uint32_t(PROGRAM_VALUE_NONE), first->value_type_);

        const AttributeReader::Result second = attributes.Next();

        CHECK_TRUE(second.has_value());
        CHECK_TRUE(second->name_ == string_view("label"));
        CHECK_EQUAL(uint32_t(PROGRAM_VALUE_TEXT), second->value_type_);
        CHECK_EQUAL(11u, second->text_.length());
        STRNCMP_EQUAL("hello world", second->text_.data(), 11);

        const AttributeReader::Result third = attributes.Next();

        CHECK_TRUE(third.has_value());
        CHECK_TRUE(third->name_ == string_view("count"));
        CHECK_EQUAL(uint32_t(PROGRAM_VALUE_NUMBER), third->value_type_);
        CHECK_EQUAL(0x1234567890ULL, third->number_);

        CHECK_TRUE(attributes.Done());
    }

    TEST(AttributeReaderTests, ANoneValueWithABodyIsRefused)
    {
        CheckAttributeRefused("plain", PROGRAM_VALUE_NONE, Text("x"), 1);
    }

    TEST(AttributeReaderTests, ANumberOfTheWrongLengthIsRefused)
    {
        const uint8_t number[16] = {42};

        for (const uint32_t length : {0, 1, 7, 9, 16})
        {
            CheckAttributeRefused("count", PROGRAM_VALUE_NUMBER, byte_view(number, length), length);
        }
    }

    TEST(AttributeReaderTests, AnEmptyTextIsRefused)
    {
        CheckAttributeRefused("label", PROGRAM_VALUE_TEXT, byte_view(), 0);
    }

    TEST(AttributeReaderTests, AValueOfTypeTheKernelDoesntKnowIsRefused)
    {
        CheckAttributeRefused("odd", 3, byte_view(), 0);
        CheckAttributeRefused("odd", 0xFFFF, byte_view(), 0);
    }

    TEST(AttributeReaderTests, ATextThatIsNotPrintableIsRefused)
    {
        for (const uint8_t character : {uint8_t{0}, uint8_t{'\n'}, uint8_t{0x7F}, uint8_t{0x80}})
        {
            const uint8_t text[] = {'a', character, 'b'};

            CheckAttributeRefused("label", PROGRAM_VALUE_TEXT, byte_view(text, sizeof(text)), sizeof(text));
        }
    }

    TEST(AttributeReaderTests, AValueCutOffByTheEndIsRefused)
    {
        uint8_t bytes[128] = {};
        uint8_t number[4] = {};
        size_t size = 0;

        PutAttribute(bytes, size, "count", PROGRAM_VALUE_NUMBER, byte_view(number, sizeof(number)), sizeof(uint64_t));

        AttributeReader attributes(byte_view(bytes, size));

        CHECK_FALSE(attributes.Next());
        CHECK_TRUE(attributes.Done());
    }

    TEST(AttributeReaderTests, AShortAttributeIsRefused)
    {
        uint8_t bytes[32] = {};

        memcpy(bytes, "label", 5);

        AttributeReader attributes(byte_view(bytes, 10));

        CHECK_FALSE(attributes.Next());
        CHECK_TRUE(attributes.Done());
    }

    TEST(EntryReaderTests, AnEntryComesBackAsBuilt)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);

        const EntryReader::Result entry = FirstEntry();

        CHECK_TRUE(entry.has_value());
        CHECK_EQUAL(uint32_t(PROGRAM_ENTRY_DEVICE), entry->type_);
        CHECK_TRUE(entry->name_ == string_view(DEVICE_NAME_USB));
        CHECK_TRUE(entry->attributes_.empty());
    }

    TEST(EntryReaderTests, EntriesComeBackInOrderAsBuilt)
    {
        const uint32_t types[] = {PROGRAM_ENTRY_DEVICE, PROGRAM_ENTRY_SERVE, PROGRAM_ENTRY_SYSTEM, PROGRAM_ENTRY_CHANNEL};
        const minstd::string_view names[] = {DEVICE_NAME_USB, CHANNEL_NAME_WIFI, SYSTEM_NAME_INSPECT, ChannelName(ChannelId::TEST_ECHO)};

        for (size_t i = 0; i < 4; i++)
        {
            builder.Entry(types[i], names[i]);
        }

        size_t index = 0;

        for (EntryReader reader(builder.Entries()); !reader.Done(); index++)
        {
            const EntryReader::Result entry = reader.Next();

            CHECK_TRUE(entry.has_value());

            if (entry)
            {
                CHECK(index < 4);
                CHECK_EQUAL(types[index], entry->type_);
                CHECK_TRUE(entry->name_ == names[index]);
                CHECK_TRUE(entry->attributes_.empty());
            }
        }

        CHECK_EQUAL(4, index);
    }

    TEST(EntryReaderTests, AnEntriesAttributesComeBackAsBuilt)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("count", 0x100000001ULL); //  above 32 bits
        builder.Attribute("label", "usb-2");
        builder.Attribute("plain");

        const EntryReader::Result entry = FirstEntry();

        CHECK_TRUE(entry.has_value());
        CHECK_FALSE(entry->attributes_.empty());

        AttributeReader attributes(entry->attributes_);

        const AttributeReader::Result first = attributes.Next();

        CHECK_TRUE(first.has_value());
        CHECK_TRUE(first->name_ == string_view("count"));
        CHECK_EQUAL(uint32_t(PROGRAM_VALUE_NUMBER), first->value_type_);
        CHECK_EQUAL(0x100000001ULL, first->number_);

        const AttributeReader::Result second = attributes.Next();

        CHECK_TRUE(second.has_value());
        CHECK_TRUE(second->name_ == string_view("label"));
        CHECK_EQUAL(uint32_t(PROGRAM_VALUE_TEXT), second->value_type_);
        CHECK_EQUAL(5u, second->text_.length());
        STRNCMP_EQUAL("usb-2", second->text_.data(), 5);

        const AttributeReader::Result third = attributes.Next();

        CHECK_TRUE(third.has_value());
        CHECK_TRUE(third->name_ == string_view("plain"));
        CHECK_EQUAL(uint32_t(PROGRAM_VALUE_NONE), third->value_type_);

        CHECK_TRUE(attributes.Done());
    }

    TEST(AttributeReaderTests, ANameOfTheWrongFormIsRefused)
    {
        CheckAttributeRefused("", PROGRAM_VALUE_NONE, byte_view(), 0);
        CheckAttributeRefused("a\tb", PROGRAM_VALUE_NONE, byte_view(), 0);
        CheckAttributeRefused("sixteen-letters-", PROGRAM_VALUE_NONE, byte_view(), 0);
        CheckAttributeRefused(string_view("a\0b", 3), PROGRAM_VALUE_NONE, byte_view(), 0);
    }

    //  Each attribute's own faults are AttributeReader's tests.

    TEST(EntryReaderTests, AnEntryWithAMalformedAttributeIsRefused)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("first");
        builder.Attribute("second", "two");
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
        CHECK_TRUE(FirstEntry().has_value());

        const size_t second = sizeof(ProgramRecordEntry) + sizeof(ProgramRecordAttribute);

        for (const size_t at : {sizeof(ProgramRecordEntry), second, second + offsetof(ProgramRecordAttribute, value_length_), second + sizeof(ProgramRecordAttribute)})
        {
            const uint8_t was = builder.Record().entries_[at];

            builder.Record().entries_[at] = 0;

            EntryReader reader(builder.Entries());

            CHECK_FALSE(reader.Next());
            CHECK_TRUE(reader.Done());

            builder.Record().entries_[at] = was;
        }
    }

    TEST(EntryReaderTests, AnEntryOfAnImpossibleLengthIsRefused)
    {
        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);

        for (const uint32_t length : {uint32_t{0}, uint32_t{35}, uint32_t{sizeof(ProgramRecordEntry) + 1}, uint32_t{0xFFFF}})
        {
            Put16(builder.Record().entries_ + offsetof(ProgramRecordEntry, length_), length);

            EntryReader reader(builder.Entries());

            CHECK_FALSE(reader.Next());
            CHECK_TRUE(reader.Done());
        }
    }

    TEST(EntryReaderTests, ARegionIsCutOffOnlyWhereAnEntryEnds)
    {
        const size_t first_entry = sizeof(ProgramRecordEntry) + sizeof(ProgramRecordAttribute) + sizeof(uint64_t);

        builder.Entry(PROGRAM_ENTRY_DEVICE, DEVICE_NAME_USB);
        builder.Attribute("count", 42);
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);

        const size_t full = builder.EntriesSize();

        CHECK_EQUAL(first_entry + sizeof(ProgramRecordEntry), full);

        for (size_t cut = 0; cut <= full; cut++)
        {
            const size_t whole = (cut >= full) ? 2 : ((cut >= first_entry) ? 1 : 0);
            const bool at_an_end = (cut == 0) || (cut == first_entry) || (cut == full);

            EntryReader reader(builder.Entries().first(cut));
            size_t count = 0;
            bool clean = true;

            while (!reader.Done())
            {
                const EntryReader::Result entry = reader.Next();

                if (!entry)
                {
                    clean = false;
                    break;
                }

                count++;
            }

            CHECK_EQUAL(whole, count); //  never more entries than fit whole
            CHECK_EQUAL(at_an_end, clean);
            CHECK_TRUE(reader.Done());
        }
    }
} // namespace
