// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <result>
#include <utility>

enum class handle_result_code : uint32_t
{
    SUCCESS = 0,
    BAD_HANDLE,
    STALE_HANDLE,
    TOO_MANY,
};

inline constexpr uint32_t HANDLE_GENERATION_MAX = 0xFFFFFF;

//  What the clients of a service have open, by handle.  A handle is good for the client it was given to, and names one Item
//      ever: it carries the service's instance, a number that differs at each start, and its slot's generation.  A service
//      that takes over another's table takes its instance and every slot, unused ones too.
//
//      [ instance: 32 ][ generation: 24 ][ slot: 8 ]

template <typename Item, size_t CAPACITY, size_t MAX_PER_CLIENT>
class HandleTable
{
private:
    static_assert((CAPACITY <= 256) && (MAX_PER_CLIENT <= CAPACITY));

    struct Slot
    {
        Item item_;
        uint32_t client_ = 0;
        uint32_t generation_ = 0;
        bool used_ = false;
    };

public:
    using add_result = minstd::value_result<handle_result_code, uint64_t>;
    using find_result = minstd::reference_result<handle_result_code, Item>;

    struct SlotRecord
    {
        uint32_t generation_;
        uint32_t client_;
        bool used_;
    };

    explicit HandleTable(uint32_t instance)
        : instance_(instance)
    {
    }

    bool HasRoomFor(uint32_t client) const
    {
        return FreeSlotFor(client) < CAPACITY;
    }

    //  'item' is left as it was unless this succeeds.

    add_result Add(uint32_t client, Item &&item)
    {
        const size_t free = FreeSlotFor(client);

        if (free == CAPACITY)
        {
            return minstd::unexpected(handle_result_code::TOO_MANY);
        }

        Slot &slot = slots_[free];

        slot.item_ = minstd::move(item);
        slot.client_ = client;
        slot.generation_ = (slot.generation_ + 1) & HANDLE_GENERATION_MAX;
        slot.used_ = true;

        return HandleFor(free);
    }

    find_result Find(uint32_t client, uint64_t handle)
    {
        if (static_cast<uint32_t>(handle >> 32) != instance_)
        {
            return minstd::unexpected(handle_result_code::STALE_HANDLE);
        }

        const size_t index = handle & SLOT_MASK;

        if ((index >= CAPACITY) || !slots_[index].used_ || (slots_[index].client_ != client) || (HandleFor(index) != handle))
        {
            return minstd::unexpected(handle_result_code::BAD_HANDLE);
        }

        return slots_[index].item_;
    }

    handle_result_code Remove(uint32_t client, uint64_t handle)
    {
        const find_result found = Find(client, handle);

        if (found)
        {
            Free(slots_[handle & SLOT_MASK]);
        }

        return found.result_code();
    }

    void RemoveAllOf(uint32_t client)
    {
        for (Slot &slot : slots_)
        {
            if (slot.used_ && (slot.client_ == client))
            {
                Free(slot);
            }
        }
    }

    size_t CountOf(uint32_t client) const
    {
        size_t count = 0;

        for (const Slot &slot : slots_)
        {
            count += (slot.used_ && (slot.client_ == client)) ? 1 : 0;
        }

        return count;
    }

    //  'visit(client, handle, item)' for each in use.  It may change the item, not the table.

    template <typename Visit>
    void ForEach(Visit &&visit)
    {
        for (size_t i = 0; i < CAPACITY; i++)
        {
            if (slots_[i].used_)
            {
                visit(slots_[i].client_, HandleFor(i), slots_[i].item_);
            }
        }
    }

    uint32_t Instance() const
    {
        return instance_;
    }

    SlotRecord RecordOf(size_t index) const
    {
        return SlotRecord{.generation_ = slots_[index].generation_, .client_ = slots_[index].client_, .used_ = slots_[index].used_};
    }

    const Item &ItemAt(size_t index) const
    {
        return slots_[index].item_;
    }

    Item &ItemAt(size_t index)
    {
        return slots_[index].item_;
    }

    void TakeOver(uint32_t instance)
    {
        instance_ = instance;
    }

    void Restore(size_t index, const SlotRecord &record, Item &&item)
    {
        Slot &slot = slots_[index];

        slot.item_ = minstd::move(item);
        slot.client_ = record.client_;
        slot.generation_ = record.generation_;
        slot.used_ = record.used_;
    }

private:
    static constexpr uint64_t SLOT_MASK = 0xFF;

    uint32_t instance_;
    Slot slots_[CAPACITY];

    //  CAPACITY if there is none, or the client has all it may.

    size_t FreeSlotFor(uint32_t client) const
    {
        size_t free = CAPACITY;
        size_t held = 0;

        for (size_t i = 0; i < CAPACITY; i++)
        {
            if (!slots_[i].used_)
            {
                free = (free == CAPACITY) ? i : free;
            }
            else if (slots_[i].client_ == client)
            {
                held++;
            }
        }

        return (held < MAX_PER_CLIENT) ? free : CAPACITY;
    }

    uint64_t HandleFor(size_t index) const
    {
        return (static_cast<uint64_t>(instance_) << 32) | (static_cast<uint64_t>(slots_[index].generation_) << 8) | index;
    }

    static void Free(Slot &slot)
    {
        slot.item_ = Item();
        slot.used_ = false;
    }
};
