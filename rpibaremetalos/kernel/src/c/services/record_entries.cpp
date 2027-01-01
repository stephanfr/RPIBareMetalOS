// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/record_entries.h"

#include <stddef.h>

#include "uapi/program_record.h"

namespace
{
    using minstd::byte_view;
    using minstd::string_view;

    constexpr auto MALFORMED = minstd::simple_success_or_failure::FAILURE;

    bool Printable(byte_view text)
    {
        for (size_t i = 0; i < text.length(); i++)
        {
            if ((text[i] < 0x20) || (text[i] > 0x7E))
            {
                return false;
            }
        }

        return true;
    }

    string_view AsText(byte_view text)
    {
        return string_view(reinterpret_cast<const char *>(text.data()), text.length());
    }
} // namespace

RecordNameResult RecordName(byte_view field)
{
    size_t length = 0;

    while ((length < field.length()) && (field[length] != 0))
    {
        length++;
    }

    if ((length == 0) || (length == field.length()) || !Printable(field.first(length)))
    {
        return minstd::unexpected(MALFORMED);
    }

    for (size_t i = length; i < field.length(); i++)
    {
        if (field[i] != 0)
        {
            return minstd::unexpected(MALFORMED);
        }
    }

    return AsText(field.first(length));
}

AttributeReader::Result AttributeReader::Next()
{
    const byte_view attribute = rest_;

    rest_ = byte_view();            //  there is no next one after a malformed one

    if (attribute.length() < sizeof(ProgramRecordAttribute))
    {
        return minstd::unexpected(MALFORMED);
    }

    const RecordNameResult name = RecordName(attribute.subview(offsetof(ProgramRecordAttribute, name_), PROGRAM_ATTRIBUTE_NAME_LENGTH));
    const uint32_t type = attribute.le16(offsetof(ProgramRecordAttribute, value_type_));
    const size_t length = attribute.le16(offsetof(ProgramRecordAttribute, value_length_));
    const byte_view values = attribute.subview(sizeof(ProgramRecordAttribute));

    if (!name || (length > values.length()))
    {
        return minstd::unexpected(MALFORMED);
    }

    const byte_view value = values.first(length);
    RecordAttribute result = {.name_ = *name, .value_type_ = type};

    switch (type)
    {
    case PROGRAM_VALUE_NONE:
        if (length != 0)
        {
            return minstd::unexpected(MALFORMED);
        }
        break;

    case PROGRAM_VALUE_NUMBER:
        if (length != sizeof(uint64_t))
        {
            return minstd::unexpected(MALFORMED);
        }

        result.number_ = value.le64(0);
        break;

    case PROGRAM_VALUE_TEXT:
        if ((length == 0) || !Printable(value))
        {
            return minstd::unexpected(MALFORMED);
        }

        result.text_ = AsText(value);
        break;

    default:
        return minstd::unexpected(MALFORMED);
    }

    rest_ = values.subview(length);

    return result;
}

EntryReader::Result EntryReader::Next()
{
    const byte_view entries = rest_;

    rest_ = byte_view();

    if (entries.length() < sizeof(ProgramRecordEntry))
    {
        return minstd::unexpected(MALFORMED);
    }

    const size_t length = entries.le16(offsetof(ProgramRecordEntry, length_));

    if ((length < sizeof(ProgramRecordEntry)) || (length > entries.length()))
    {
        return minstd::unexpected(MALFORMED);
    }

    const byte_view entry = entries.first(length);
    const RecordNameResult name = RecordName(entry.subview(offsetof(ProgramRecordEntry, name_), PROGRAM_NAME_LENGTH));

    if (!name)
    {
        return minstd::unexpected(MALFORMED);
    }

    const byte_view attributes = entry.subview(sizeof(ProgramRecordEntry));

    for (AttributeReader reader(attributes); !reader.Done();)
    {
        if (!reader.Next())
        {
            return minstd::unexpected(MALFORMED);
        }
    }

    rest_ = entries.subview(length);

    return RecordEntry{.type_ = entry.le16(offsetof(ProgramRecordEntry, type_)), .name_ = *name, .attributes_ = attributes};
}
