// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Reads the entries of a program's record (uapi/program_record.h) and their attributes, and checks their form only: what a type or a
//      name means is for the caller.  Pure, so the host tests compile it.
//
//      for (EntryReader entries(bytes); !entries.Done();)
//      {
//          const EntryReader::Result entry = entries.Next();
//          if (!entry) { ...malformed, and there is no next one... }
//      }
//
//  Names and values lie in the record's bytes, which must outlive them.

#include <stdint.h>

#include <bytes>
#include <result>
#include <string_view>

struct RecordAttribute
{
    minstd::string_view name_;
    uint32_t value_type_ = 0;       //  PROGRAM_VALUE_*: says which of the two below is set, if any
    uint64_t number_ = 0;
    minstd::string_view text_;
};

//  A NUL-padded name that fills 'field': printable, not empty, and with nothing after its end.

using RecordNameResult = minstd::value_result<minstd::simple_success_or_failure, minstd::string_view>;

RecordNameResult RecordName(minstd::byte_view field);

class AttributeReader
{
public:
    using Result = minstd::value_result<minstd::simple_success_or_failure, RecordAttribute>;

    explicit AttributeReader(minstd::byte_view attributes)
        : rest_(attributes)
    {
    }

    bool Done() const
    {
        return rest_.empty();
    }

    Result Next();

private:
    minstd::byte_view rest_;
};

struct RecordEntry
{
    uint32_t type_ = 0;             //  any number: PROGRAM_ENTRY_* are those the kernel knows
    minstd::string_view name_;
    minstd::byte_view attributes_;  //  well formed
};

class EntryReader
{
public:
    using Result = minstd::value_result<minstd::simple_success_or_failure, RecordEntry>;

    explicit EntryReader(minstd::byte_view entries)
        : rest_(entries)
    {
    }

    bool Done() const
    {
        return rest_.empty();
    }

    Result Next();

private:
    minstd::byte_view rest_;
};
