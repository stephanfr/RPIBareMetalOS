// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "task/channel_registry.h"

#include <atomic>
#include <fixed_string>

#include "task/append_only_list.h"

namespace
{
    using minstd::string_view;

    constexpr uint32_t SYSTEM_COUNT = static_cast<uint32_t>(ChannelId::SYSTEM_COUNT);

    struct FoundChannel
    {
        explicit FoundChannel(string_view name)
            : name_(name.data(), name.length())
        {
        }

        const minstd::fixed_string<CHANNEL_NAME_LENGTH> name_;
        ChannelShape shape_;                    //  written before has_shape_ is set, and never after
        minstd::atomic<bool> has_shape_{false};

        string_view Name() const
        {
            return string_view(name_.data(), name_.length());
        }
    };

    AppendOnlyList<FoundChannel> found_channels;

    minstd::optional<ChannelId> FindSystemChannel(string_view name)
    {
        for (const ChannelDefinition &channel : SYSTEM_CHANNELS)
        {
            if (channel.name_ == name)
            {
                return channel.id_;
            }
        }

        return minstd::nullopt;
    }

    ChannelId IdOf(uint32_t found_index)
    {
        return static_cast<ChannelId>(SYSTEM_COUNT + found_index);
    }

    minstd::optional<minstd::reference_wrapper<FoundChannel>> Found(ChannelId id)
    {
        return IsSystemChannel(id) ? minstd::nullopt : found_channels.At(static_cast<uint32_t>(id) - SYSTEM_COUNT);
    }
} // namespace

minstd::optional<ChannelId> FindChannel(string_view name)
{
    minstd::optional<ChannelId> found = FindSystemChannel(name);

    if (!found)
    {
        found_channels.ForEach([&found, name](uint32_t index, const FoundChannel &channel)
                               {
                                   if (channel.Name() == name)
                                   {
                                       found = IdOf(index);
                                   }

                                   return !found;
                               });
    }

    return found;
}

minstd::optional<ChannelId> FindOrAddChannel(string_view name)
{
    if (const minstd::optional<ChannelId> system = FindSystemChannel(name))
    {
        return system;
    }

    const auto found = found_channels.FindOrAppend([name](const FoundChannel &channel) { return channel.Name() == name; }, name);

    return found ? minstd::optional<ChannelId>(IdOf(found->index_)) : minstd::nullopt;
}

uint32_t ChannelCount()
{
    return SYSTEM_COUNT + found_channels.Size();
}

string_view ChannelName(ChannelId id)
{
    if (IsSystemChannel(id))
    {
        return SYSTEM_CHANNELS[static_cast<uint32_t>(id)].name_;
    }

    const auto found = Found(id);

    return found ? found->get().Name() : string_view();
}

minstd::optional<ChannelShape> ShapeOfChannel(ChannelId id)
{
    if (IsSystemChannel(id))
    {
        return SYSTEM_CHANNELS[static_cast<uint32_t>(id)].shape_;
    }

    const auto found = Found(id);

    return (found && found->get().has_shape_.load(minstd::memory_order_acquire)) ? minstd::optional<ChannelShape>(found->get().shape_) : minstd::nullopt;
}

void SetChannelShape(ChannelId id, const ChannelShape &shape)
{
    const auto found = Found(id);

    if (found && !found->get().has_shape_.load(minstd::memory_order_acquire))
    {
        found->get().shape_ = shape;
        found->get().has_shape_.store(true, minstd::memory_order_release);
    }
}

bool HasPacketRings(ChannelId id)
{
    const minstd::optional<ChannelShape> shape = ShapeOfChannel(id);

    return shape && shape->packet_rings_;
}

size_t ChannelDataSize(ChannelId id)
{
    const minstd::optional<ChannelShape> shape = ShapeOfChannel(id);

    return shape ? shape->data_size_ : 0;
}
