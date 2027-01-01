// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <array>
#include <bytes>

#include <minimaltcpip.h>

#include "program_swap.h"

//  A stack's state through the kernel's calls (program_swap.h), piece by piece.

class StatePasser final : public minimaltcpip::state_sink
{
public:
    void write(minstd::byte_view bytes) override;

    //  After the last write().  False if the kernel didn't take all of it.

    bool Finish();

private:
    minstd::array<uint8_t, PROGRAM_STATE_MAX> piece_;
    size_t used_ = 0;
    bool first_ = true;
    bool taken_ = true;

    void PassPiece();
};

class StateTaker final : public minimaltcpip::state_source
{
public:
    //  False if nothing was passed on, or all of it has been read.

    bool HasMore();

    minstd::simple_result read(minstd::byte_region bytes) override;

private:
    minstd::array<uint8_t, PROGRAM_STATE_MAX> piece_;
    minstd::byte_view unread_;
};
