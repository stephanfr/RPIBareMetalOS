// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What a channel's server lets each client ask for, from the client's signed record (sc_ChannelClientGrant(), channels.h).  For drivers
//      and services alike, so it needs only include/uapi.
//
//      struct Rights
//      {
//          static bool Understands(const ScopeAttribute &attribute);           //  by its name, and the type of its value
//      };
//
//      static ScopesOfClients<Rights, 8> clients;
//      const ClientScopes &scopes = clients.Of(channel, from.client);          //  for each request
//      const bool allowed = scopes.AnyLine([&](const ScopeLine &line) { return ...; });
//      clients.Forget(from.client);                                            //  on CHANNEL_CLIENT_EXITED
//
//  Each line is a scope of its own, so a request needs one line that allows all of it.

#include <stddef.h>
#include <stdint.h>

#include "program_record.h"
#include "system_calls.h"

struct ScopeAttribute
{
    const char *name_;          //  NUL-terminated
    uint32_t value_type_;       //  PROGRAM_VALUE_*
    uint64_t number_;
    const char *text_;          //  not terminated, and there as long as the client is known
    uint32_t text_length_;

    template <size_t N>
    bool Is(const char (&name)[N]) const
    {
        for (size_t i = 0; i < N; i++)
        {
            if (name_[i] != name[i])
            {
                return false;
            }
        }

        return true;
    }

    template <size_t N>
    bool Is(const char (&name)[N], uint32_t value_type) const
    {
        return (value_type_ == value_type) && Is(name);
    }
};

class ScopeLine
{
public:
    ScopeLine(const uint8_t *attributes, size_t length)
        : attributes_(attributes),
          length_(length)
    {
    }

    //  False if the line is malformed, which the kernel never gives.

    template <typename Visit>
    bool ForEach(Visit &&visit) const
    {
        for (size_t offset = 0; offset < length_;)
        {
            ProgramRecordAttribute header;

            if (length_ - offset < sizeof(header))
            {
                return false;
            }

            __builtin_memcpy(&header, attributes_ + offset, sizeof(header));
            offset += sizeof(header);

            if ((header.value_length_ > length_ - offset) || (header.name_[sizeof(header.name_) - 1] != 0) ||
                ((header.value_type_ == PROGRAM_VALUE_NUMBER) && (header.value_length_ != sizeof(uint64_t))))
            {
                return false;
            }

            ScopeAttribute attribute = {.name_ = header.name_, .value_type_ = header.value_type_, .number_ = 0, .text_ = nullptr, .text_length_ = 0};

            if (header.value_type_ == PROGRAM_VALUE_NUMBER)
            {
                __builtin_memcpy(&attribute.number_, attributes_ + offset, sizeof(attribute.number_));
            }
            else if (header.value_type_ == PROGRAM_VALUE_TEXT)
            {
                attribute.text_ = reinterpret_cast<const char *>(attributes_ + offset);
                attribute.text_length_ = header.value_length_;
            }

            visit(attribute);
            offset += header.value_length_;
        }

        return true;
    }

private:
    const uint8_t *attributes_;
    size_t length_;
};

class ClientScopes
{
private:
    enum class Holder : uint32_t
    {
        NOBODY = 0,             //  may ask for nothing
        PROCESS,
        KERNEL,                 //  may ask for anything
    };

public:
    //  One may ask for nothing.

    ClientScopes() = default;

    ClientScopes(const ClientScopes &) = delete;
    ClientScopes &operator=(const ClientScopes &) = delete;

    bool Unlimited() const
    {
        return holder_ == Holder::KERNEL;
    }

    //  'visit(line)' for each, until one returns true.  True if one did, or for the kernel, which has no lines.

    template <typename Visit>
    bool AnyLine(Visit &&visit) const
    {
        if (holder_ != Holder::PROCESS)
        {
            return Unlimited();
        }

        for (size_t offset = 0; length_ - offset >= sizeof(ProgramRecordEntry);)
        {
            const size_t length = EntryLength(offset);

            if (length == 0)
            {
                return false;
            }

            if (visit(ScopeLine(bytes_ + offset + sizeof(ProgramRecordEntry), length - sizeof(ProgramRecordEntry))))
            {
                return true;
            }

            offset += length;
        }

        return false;
    }

    //  Asks the kernel for them.  False, and the client may ask for nothing, if it has gone or one attribute isn't understood.

    template <typename Rights>
    bool Load(uint32_t channel, uint32_t client)
    {
        uint64_t length = 0;
        const int result = sc_ChannelClientGrant(channel, client, bytes_, sizeof(bytes_), &length);

        holder_ = Holder::NOBODY;

        if (result == CHANNEL_FROM_KERNEL)
        {
            holder_ = Holder::KERNEL;
            return true;
        }

        if ((result != CHANNEL_SUCCESS) || (length > sizeof(bytes_)))
        {
            return false;
        }

        length_ = length;
        holder_ = AllUnderstood<Rights>() ? Holder::PROCESS : Holder::NOBODY;

        return holder_ == Holder::PROCESS;
    }

private:
    Holder holder_ = Holder::NOBODY;
    size_t length_ = 0;
    uint8_t bytes_[PROGRAM_RECORD_ENTRIES_SIZE] = {};

    //  0 if it makes no sense.

    size_t EntryLength(size_t offset) const
    {
        ProgramRecordEntry entry;

        __builtin_memcpy(&entry, bytes_ + offset, sizeof(entry));

        return ((entry.length_ >= sizeof(entry)) && (entry.length_ <= length_ - offset)) ? entry.length_ : 0;
    }

    template <typename Rights>
    bool AllUnderstood() const
    {
        size_t offset = 0;

        while (length_ - offset >= sizeof(ProgramRecordEntry))
        {
            const size_t length = EntryLength(offset);
            bool understood = (length != 0);

            if (!understood || !ScopeLine(bytes_ + offset + sizeof(ProgramRecordEntry), length - sizeof(ProgramRecordEntry))
                                    .ForEach([&understood](const ScopeAttribute &attribute) { understood = understood && Rights::Understands(attribute); }) ||
                !understood)
            {
                return false;
            }

            offset += length;
        }

        return offset == length_;
    }
};

//  Those of the last CLIENTS that asked: one that it no longer has, it asks the kernel for again.

template <typename Rights, uint32_t CLIENTS>
class ScopesOfClients
{
public:
    //  Good until the next call.  What a client has never changes, and process ids aren't used again, so they stay right until Forget().
    //      The kernel's id isn't proof of its sender, so for that the kernel is asked each time.

    const ClientScopes &Of(uint32_t channel, uint32_t client)
    {
        if (client != CHANNEL_KERNEL_CLIENT)
        {
            for (uint32_t i = 0; i < CLIENTS; i++)
            {
                if ((ids_[i] == client) && (channels_[i] == channel))
                {
                    return scopes_[i];
                }
            }
        }

        const uint32_t slot = next_;
        const bool loaded = scopes_[slot].template Load<Rights>(channel, client);

        ids_[slot] = (loaded && (client != CHANNEL_KERNEL_CLIENT)) ? client : NO_CLIENT;
        channels_[slot] = channel;
        next_ = (ids_[slot] != NO_CLIENT) ? (slot + 1) % CLIENTS : slot;

        return scopes_[slot];
    }

    void Forget(uint32_t client)
    {
        for (uint32_t i = 0; i < CLIENTS; i++)
        {
            ids_[i] = (ids_[i] == client) ? NO_CLIENT : ids_[i];
        }
    }

private:
    static constexpr uint32_t NO_CLIENT = CHANNEL_KERNEL_CLIENT;

    uint32_t ids_[CLIENTS] = {};
    uint32_t channels_[CLIENTS] = {};
    uint32_t next_ = 0;
    ClientScopes scopes_[CLIENTS];
};
