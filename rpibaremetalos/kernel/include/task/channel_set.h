// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <concepts>

#include "uapi/channels.h"

enum class ChannelId : uint32_t;          //  task/channel_registry.h

//  The channels of one program, for bookkeeping: at most PROGRAM_MAX_CHANNELS, and more are left out.  It gives nobody a right: what a
//      program may use is in its GrantTable (task/grant_table.h).

class ChannelSet
{
public:
    constexpr ChannelSet() = default;

    template <typename... Ids>
        requires(minstd::same_as<Ids, ChannelId> && ...)
    constexpr ChannelSet(ChannelId first, Ids... others)
    {
        Add(first);
        (Add(others), ...);
    }

    constexpr void Add(ChannelId id)
    {
        if (Contains(id) || (count_ == PROGRAM_MAX_CHANNELS))
        {
            return;
        }

        ids_[count_++] = id;

        for (size_t i = count_ - 1; (i > 0) && (ids_[i] < ids_[i - 1]); i--)
        {
            const ChannelId larger = ids_[i - 1];

            ids_[i - 1] = ids_[i];
            ids_[i] = larger;
        }
    }

    constexpr bool Contains(ChannelId id) const
    {
        return !ForEach([id](ChannelId member) { return member != id; });
    }

    constexpr bool Contains(const ChannelSet &others) const
    {
        return others.ForEach([this](ChannelId id) { return Contains(id); });
    }

    constexpr bool Empty() const
    {
        return count_ == 0;
    }

    //  In the order of the ids, until 'action' returns false, which this then does too.

    template <typename Action>
    constexpr bool ForEach(Action &&action) const
    {
        for (size_t i = 0; i < count_; i++)
        {
            if (!action(ids_[i]))
            {
                return false;
            }
        }

        return true;
    }

    constexpr ChannelSet operator|(const ChannelSet &others) const
    {
        ChannelSet both = *this;

        others.ForEach([&both](ChannelId id)
                       {
                           both.Add(id);
                           return true;
                       });

        return both;
    }

    constexpr bool operator==(const ChannelSet &others) const
    {
        return Contains(others) && others.Contains(*this);
    }

private:
    minstd::array<ChannelId, PROGRAM_MAX_CHANNELS> ids_{};
    size_t count_ = 0;
};
