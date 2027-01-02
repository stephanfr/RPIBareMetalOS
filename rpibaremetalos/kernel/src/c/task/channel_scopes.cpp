// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "task/channel_scopes.h"

#include <stdint.h>

#include "services/record_entries.h"
#include "uapi/program_record.h"

namespace
{
    using minstd::byte_region;
    using minstd::byte_view;
    using minstd::string_view;

    //  Calls 'visit' with each word of 'list', until one returns false.  A space at either end, or two together, make an empty word.

    template <typename Visit>
    bool ForEachWord(string_view list, Visit &&visit)
    {
        size_t start = 0;

        for (size_t i = 0; i <= list.length(); i++)
        {
            if ((i == list.length()) || (list[i] == ' '))
            {
                if (!visit(list.substr(start, i - start)))
                {
                    return false;
                }

                start = i + 1;
            }
        }

        return true;
    }

    bool Contains(string_view list, string_view name)
    {
        return !ForEachWord(list, [name](string_view word) { return word != name; });
    }

    //  Calls 'visit' with each attribute that isn't the kernel's, and its bytes.

    template <typename Visit>
    void ForEachServersAttribute(byte_view attributes, Visit &&visit)
    {
        size_t offset = 0;

        for (AttributeReader reader(attributes); !reader.Done();)
        {
            const AttributeReader::Result attribute = reader.Next();

            if (!attribute)
            {
                return;
            }

            const size_t length = sizeof(ProgramRecordAttribute) + attributes.le16(offset + offsetof(ProgramRecordAttribute, value_length_));

            if (!IsKernelsAttribute(attribute->name_))
            {
                visit(attribute->name_, attributes.subview(offset, length));
            }

            offset += length;
        }
    }
} // namespace

bool IsKernelsAttribute(string_view name)
{
    return (name == string_view(PROGRAM_ATTRIBUTE_RINGS)) || (name == string_view(PROGRAM_ATTRIBUTE_RESTART_SERVER));
}

bool IsListOfAttributes(string_view list)
{
    return ForEachWord(list, [](string_view word) { return !word.empty() && (word.length() < PROGRAM_ATTRIBUTE_NAME_LENGTH) && !IsKernelsAttribute(word); });
}

string_view UnderstoodByServer(byte_view entries, string_view channel)
{
    for (EntryReader reader(entries); !reader.Done();)
    {
        const EntryReader::Result entry = reader.Next();

        if (!entry)
        {
            break;
        }

        if ((entry->type_ != PROGRAM_ENTRY_SERVE) || (entry->name_ != channel))
        {
            continue;
        }

        for (AttributeReader attributes(entry->attributes_); !attributes.Done();)
        {
            const AttributeReader::Result attribute = attributes.Next();

            if (attribute && (attribute->name_ == string_view(PROGRAM_ATTRIBUTE_UNDERSTANDS)))
            {
                return attribute->text_;
            }
        }
    }

    return {};
}

template <typename Action>
void ChannelScopes::ForEachLine(Action &&action) const
{
    for (EntryReader reader(entries_); !reader.Done();)
    {
        const EntryReader::Result entry = reader.Next();

        if (!entry)
        {
            return;
        }

        if ((entry->type_ == PROGRAM_ENTRY_CHANNEL) && (entry->name_ == channel_))
        {
            action(*entry);
        }
    }
}

bool ChannelScopes::UnderstoodBy(string_view list) const
{
    bool understood = true;

    ForEachLine([&](const RecordEntry &line)
                { ForEachServersAttribute(line.attributes_, [&](string_view name, byte_view) { understood = understood && Contains(list, name); }); });

    return understood;
}

size_t ChannelScopes::CopyTo(byte_region to) const
{
    size_t needed = 0;

    ForEachLine([&](const RecordEntry &line)
                {
                    needed += sizeof(ProgramRecordEntry);
                    ForEachServersAttribute(line.attributes_, [&](string_view, byte_view bytes) { needed += bytes.length(); });
                });

    if (needed > to.length())
    {
        return needed;
    }

    size_t written = 0;

    ForEachLine([&](const RecordEntry &line)
                {
                    const size_t start = written;
                    ProgramRecordEntry entry = {.type_ = PROGRAM_ENTRY_CHANNEL, .length_ = 0, .name_ = {}};

                    byte_region(reinterpret_cast<uint8_t *>(entry.name_), sizeof(entry.name_) - 1)
                        .copy_in(0, byte_view(reinterpret_cast<const uint8_t *>(channel_.data()), channel_.length()));

                    written += sizeof(entry);
                    ForEachServersAttribute(line.attributes_, [&](string_view, byte_view bytes) { written += to.copy_in(written, bytes); });

                    entry.length_ = static_cast<uint16_t>(written - start);
                    to.copy_in(start, byte_view(reinterpret_cast<const uint8_t *>(&entry), sizeof(entry)));
                });

    return needed;
}
