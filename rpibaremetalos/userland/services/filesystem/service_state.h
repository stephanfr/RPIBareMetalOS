// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "filesystem.h"
#include "handle_table.h"

//  What the service passes to the one that replaces it (program_swap.h): its handle table, each file named by where its directory
//      entry is on the card.  The two may be different versions, so a change to any of this needs a new LAYOUT.

struct FileSlotState
{
    uint64_t location_;             //  0 for a file the service itself could not take over
    uint32_t generation_;           //  of an unused slot too, so an old handle never names a new file
    uint32_t client_;
    uint32_t volume_;
    uint32_t flags_;                //  FILESYSTEM_OPEN_*
    uint32_t used_;
    uint32_t reserved_;
};

template <size_t CAPACITY>
struct ServiceState
{
    static constexpr uint32_t LAYOUT = 1;

    uint32_t layout_;
    uint32_t instance_;
    uint32_t volumes_;
    uint32_t slot_count_;
    FileSlotState slots_[CAPACITY];

    static constexpr uint64_t LengthFor(uint64_t slots)
    {
        return offsetof(ServiceState, slots_) + (slots * sizeof(FileSlotState));
    }

    //  'length' bytes of this were passed.  A location is not checked: only the card can say what is there.

    bool IsValid(uint64_t length) const
    {
        if ((length < LengthFor(0)) || (layout_ != LAYOUT) || (slot_count_ > CAPACITY) || (length != LengthFor(slot_count_)))
        {
            return false;
        }

        for (size_t i = 0; i < slot_count_; i++)
        {
            const FileSlotState &slot = slots_[i];

            if ((slot.generation_ > HANDLE_GENERATION_MAX) || (slot.used_ > 1) || ((slot.flags_ & ~FILESYSTEM_OPEN_FLAGS) != 0) ||
                ((slot.used_ != 0) && (slot.volume_ >= volumes_)))
            {
                return false;
            }
        }

        return true;
    }
};
