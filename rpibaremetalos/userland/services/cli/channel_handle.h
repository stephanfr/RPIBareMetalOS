// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <optional>

#include "system_calls.h"

//  This program's handle for a channel that its record lets it call (channels.h), connected once.
//
//      ChannelHandle channel(CHANNEL_NAME_USB);
//      if (const minstd::optional<uint32_t> handle = channel.Connect()) { sc_ChannelCall(*handle, &call); }

class ChannelHandle
{
public:
    //  'name' is a literal.

    constexpr explicit ChannelHandle(const char *name)
        : name_(name)
    {
    }

    //  Empty if the kernel refused, which it does only to a program without the right.

    minstd::optional<uint32_t> Connect()
    {
        uint32_t handle;
        uint64_t data_size;

        if (!handle_ && (sc_ChannelConnect(name_, &handle, &data_size) == CHANNEL_SUCCESS))
        {
            handle_ = handle;
        }

        return handle_;
    }

private:
    const char *name_;
    minstd::optional<uint32_t> handle_;
};
