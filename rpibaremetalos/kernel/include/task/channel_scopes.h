// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What limits a process on one channel it calls: the attributes on that channel's lines of its record (uapi/program_record.h), but for
//      those the kernel enforces itself.  The kernel only compares their names; what they mean is the server's to say.  Pure, so the
//      host tests compile it.
//
//      const ChannelScopes scopes(entries, CHANNEL_NAME_FILESYSTEM);
//      if (scopes.UnderstoodBy("read write path")) { ... }
//
//  It refers to the record's entries, which must outlive it and be well formed.

#include <stddef.h>

#include <bytes>
#include <string_view>

//  The attributes of a PROGRAM_ENTRY_CHANNEL that no server sees.

bool IsKernelsAttribute(minstd::string_view name);

//  Of PROGRAM_ATTRIBUTE_UNDERSTANDS: attribute names with one space between them, none of them the kernel's.

bool IsListOfAttributes(minstd::string_view list);

//  The list of the program that has these entries, as the channel's server: empty if it enforces none.  With several, the first.

minstd::string_view UnderstoodByServer(minstd::byte_view entries, minstd::string_view channel);

class ChannelScopes
{
public:
    ChannelScopes() = default;

    ChannelScopes(minstd::byte_view entries, minstd::string_view channel)
        : entries_(entries),
          channel_(channel)
    {
    }

    //  Whether the server's list has every attribute.

    bool UnderstoodBy(minstd::string_view list) const;

    //  The channel's lines, as ProgramRecordEntry, one after another.  Returns how many bytes they are: with less room than that
    //      nothing is written.

    size_t CopyTo(minstd::byte_region to) const;

private:
    minstd::byte_view entries_;
    minstd::string_view channel_;

    template <typename Action>
    void ForEachLine(Action &&action) const;
};
