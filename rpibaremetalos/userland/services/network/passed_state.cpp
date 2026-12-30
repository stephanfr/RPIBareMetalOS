// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "passed_state.h"

#include "system_calls.h"

void StatePasser::write(minstd::byte_view bytes)
{
    while (!bytes.empty())
    {
        const size_t copied = minstd::byte_region(piece_).copy_in(used_, bytes);

        used_ += copied;
        bytes = bytes.subview(copied);

        if (used_ == piece_.size())
        {
            PassPiece();
        }
    }
}

bool StatePasser::Finish()
{
    PassPiece();

    return taken_;
}

void StatePasser::PassPiece()
{
    const int result = first_ ? sc_ProgramPassState(piece_.data(), used_) : sc_ProgramPassMoreState(piece_.data(), used_);

    taken_ = taken_ && (result == PROGRAM_SUCCESS);
    first_ = false;
    used_ = 0;
}

bool StateTaker::HasMore()
{
    uint64_t length = 0;

    if (unread_.empty() && (sc_ProgramTakeState(piece_.data(), piece_.size(), &length) == PROGRAM_SUCCESS))
    {
        unread_ = minstd::byte_view(piece_).first(length);
    }

    return !unread_.empty();
}

minstd::simple_result StateTaker::read(minstd::byte_region bytes)
{
    size_t read = 0;

    while (read < bytes.length())
    {
        if (!HasMore())
        {
            return minstd::unexpected(minstd::simple_success_or_failure::FAILURE);
        }

        const size_t copied = bytes.copy_in(read, unread_);

        read += copied;
        unread_ = unread_.subview(copied);
    }

    return {};
}
