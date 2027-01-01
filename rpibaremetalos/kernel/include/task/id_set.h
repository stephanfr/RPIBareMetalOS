// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <concepts>

//  A set of the ids of an enum that ends in COUNT, for bookkeeping.  It gives nobody a right: what a program may use is in its
//      GrantTable (task/grant_table.h).

template <typename Id>
class IdSet
{
public:
    constexpr IdSet() = default;

    template <typename... Ids>
        requires(minstd::same_as<Ids, Id> && ...)
    constexpr IdSet(Id first, Ids... others)
    {
        Add(first);
        (Add(others), ...);
    }

    constexpr void Add(Id id)
    {
        if (id < Id::COUNT)
        {
            members_[static_cast<uint32_t>(id)] = true;
        }
    }

    constexpr bool Contains(Id id) const
    {
        return (id < Id::COUNT) && members_[static_cast<uint32_t>(id)];
    }

    constexpr bool Contains(const IdSet &others) const
    {
        return others.ForEach([this](Id id) { return Contains(id); });
    }

    constexpr bool Empty() const
    {
        return ForEach([](Id) { return false; });
    }

    //  In the enum's order, until 'action' returns false, which this then does too.

    template <typename Action>
    constexpr bool ForEach(Action &&action) const
    {
        for (uint32_t id = 0; id < SIZE; id++)
        {
            if (members_[id] && !action(static_cast<Id>(id)))
            {
                return false;
            }
        }

        return true;
    }

    constexpr IdSet operator|(const IdSet &others) const
    {
        IdSet both = *this;

        others.ForEach([&both](Id id)
                       {
                           both.Add(id);
                           return true;
                       });

        return both;
    }

    constexpr bool operator==(const IdSet &) const = default;

private:
    static constexpr uint32_t SIZE = static_cast<uint32_t>(Id::COUNT);

    bool members_[SIZE] = {};
};
