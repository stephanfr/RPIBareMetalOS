// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "fake_client_grants.h"

#include <string.h>

#include <array>

#include "uapi/channels.h"
#include "uapi/program_record.h"
#include "uapi/system_calls.h"

namespace
{
    struct Client
    {
        uint32_t id_ = 0;
        bool used_ = false;
        minstd::byte_buffer<PROGRAM_RECORD_ENTRIES_SIZE> entries_;
    };

    Client clients[FakeClientGrants::MAX_CLIENTS];
    Client others;                  //  its id is of no meaning
    bool kernel_calls = true;
    uint32_t asked = 0;

    minstd::array<uint32_t, FakeClientGrants::MAX_CLIENTS> exited;
    size_t exited_count = 0;

    bool HasExited(uint32_t id)
    {
        for (size_t i = 0; i < exited_count; i++)
        {
            if (exited[i] == id)
            {
                return true;
            }
        }

        return false;
    }

    int Give(const Client &client, void *buffer, uint64_t capacity, uint64_t *length)
    {
        const minstd::byte_view entries = client.entries_.view();

        *length = entries.length();

        if (entries.length() > capacity)
        {
            return CHANNEL_TOO_LONG;
        }

        memcpy(buffer, entries.data(), entries.length());

        return CHANNEL_SUCCESS;
    }

    void Reset()
    {
        for (Client &client : clients)
        {
            client.used_ = false;
        }

        others.used_ = false;
        exited_count = 0;
        kernel_calls = true;
        asked = 0;
    }
} // namespace

FakeClientGrants::FakeClientGrants()
{
    Reset();
}

FakeClientGrants::~FakeClientGrants()
{
    Reset();
}

void FakeClientGrants::Set(uint32_t id, minstd::byte_view entries)
{
    for (Client &client : clients)
    {
        client.used_ = client.used_ && (client.id_ != id);
    }

    for (Client &client : clients)
    {
        if (!client.used_)
        {
            client.id_ = id;
            client.used_ = true;
            client.entries_.clear();
            client.entries_.append(entries);
            return;
        }
    }

    FAIL("too many clients for FakeClientGrants");
}

void FakeClientGrants::Exit(uint32_t id)
{
    for (Client &client : clients)
    {
        client.used_ = client.used_ && (client.id_ != id);
    }

    CHECK_TRUE(exited_count < exited.size());
    exited[exited_count++] = id;
}

void FakeClientGrants::SetOthers(minstd::byte_view entries)
{
    others.used_ = true;
    others.entries_.clear();
    others.entries_.append(entries);
}

void FakeClientGrants::KernelCalls(bool calls)
{
    kernel_calls = calls;
}

uint32_t FakeClientGrants::Asked() const
{
    return asked;
}

extern "C" int sc_ChannelClientGrant(uint32_t, uint32_t id, void *buffer, uint64_t capacity, uint64_t *length)
{
    asked++;

    if ((id == CHANNEL_KERNEL_CLIENT) && kernel_calls)
    {
        return CHANNEL_FROM_KERNEL;
    }

    for (const Client &client : clients)
    {
        if (client.used_ && (client.id_ == id))
        {
            return Give(client, buffer, capacity, length);
        }
    }

    *length = 0;

    return (others.used_ && (id != CHANNEL_KERNEL_CLIENT) && !HasExited(id)) ? Give(others, buffer, capacity, length) : CHANNEL_NO_CLIENT;
}
