// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Builds a program's record for a test, entry by entry.  Every size in it is right after each call, so what a test then writes over the
//      record stays as it is.
//
//      builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_WIFI);
//      builder.Attribute("path", "/etc");          //  of the entry before it

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <bytes>
#include <string_view>

#include "uapi/program_record.h"

class RecordBuilder
{
public:
    RecordBuilder()
    {
        record_.magic_ = PROGRAM_RECORD_MAGIC;
        record_.version_ = 1;
        record_.abi_version_ = USER_ABI_VERSION;
        record_.kind_ = PROGRAM_KIND_DRIVER;
        SetName("net");
    }

    ProgramRecord &Record()
    {
        return record_;
    }

    minstd::byte_view RecordBytes() const
    {
        return minstd::byte_view(reinterpret_cast<const uint8_t *>(&record_), sizeof(record_));
    }

    minstd::byte_view Entries() const
    {
        return minstd::byte_view(record_.entries_, record_.entries_size_);
    }

    size_t EntriesSize() const
    {
        return record_.entries_size_;
    }

    void SetName(minstd::string_view name)
    {
        memset(record_.name_, 0, sizeof(record_.name_));
        memcpy(record_.name_, name.data(), name.length());
    }

    void Entry(uint32_t type, minstd::string_view name)
    {
        ProgramRecordEntry entry = {.type_ = static_cast<uint16_t>(type), .length_ = sizeof(ProgramRecordEntry), .name_ = {}};

        memcpy(entry.name_, name.data(), name.length());
        last_entry_ = record_.entries_size_;
        Append(&entry, sizeof(entry));
    }

    void Attribute(minstd::string_view name)
    {
        AppendAttribute(name, PROGRAM_VALUE_NONE, nullptr, 0);
    }

    void Attribute(minstd::string_view name, uint64_t number)
    {
        AppendAttribute(name, PROGRAM_VALUE_NUMBER, &number, sizeof(number));
    }

    void Attribute(minstd::string_view name, minstd::string_view text)
    {
        AppendAttribute(name, PROGRAM_VALUE_TEXT, text.data(), text.length());
    }

    void Clear()
    {
        Truncate(0);
    }

    //  Cuts the entries off, and clears what was behind.

    void Truncate(size_t size)
    {
        memset(record_.entries_ + size, 0, sizeof(record_.entries_) - size);
        record_.entries_size_ = static_cast<uint32_t>(size);
    }

private:
    void Append(const void *bytes, size_t length)
    {
        CHECK_TRUE(length <= sizeof(record_.entries_) - record_.entries_size_);

        memcpy(record_.entries_ + record_.entries_size_, bytes, length);
        record_.entries_size_ += static_cast<uint32_t>(length);
    }

    void AppendAttribute(minstd::string_view name, uint32_t type, const void *value, size_t length)
    {
        ProgramRecordAttribute attribute = {.name_ = {}, .value_type_ = static_cast<uint16_t>(type), .value_length_ = static_cast<uint16_t>(length)};

        memcpy(attribute.name_, name.data(), name.length());
        Append(&attribute, sizeof(attribute));

        if (length != 0)
        {
            Append(value, length);
        }

        const uint16_t entry_length = static_cast<uint16_t>(record_.entries_size_ - last_entry_);

        memcpy(record_.entries_ + last_entry_ + offsetof(ProgramRecordEntry, length_), &entry_length, sizeof(entry_length));
    }

    ProgramRecord record_ = {};
    size_t last_entry_ = 0;
};
