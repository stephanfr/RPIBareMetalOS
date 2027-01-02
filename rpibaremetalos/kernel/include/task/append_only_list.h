// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  A list that only grows.  An element is written in full before it can be found, and never moves or goes away after, so readers need
//      no lock and may keep a reference for good.  Several tasks may add at once, in task context: adding allocates.
//
//      AppendOnlyList<Entry> entries;
//      const auto entry = entries.FindOrAppend([&](const Entry &other) { return other.name_ == name; }, name);
//      if (entry) { entry->... }       //  else there was no memory for it

#include <stdint.h>

#include <atomic>
#include <functional>
#include <optional>
#include <result>

#include "heaps.h"

template <typename T>
class AppendOnlyList
{
private:
    struct Node
    {
        template <typename... Args>
        explicit Node(Args &&...args)
            : value_(minstd::forward<Args>(args)...)
        {
        }

        T value_;
        uint32_t index_ = 0;
        minstd::atomic<Node *> next_{nullptr};
    };

public:
    struct Entry
    {
        uint32_t index_;
        minstd::reference_wrapper<T> value_;

        T *operator->() const
        {
            return &value_.get();
        }
    };

    AppendOnlyList() = default;

    AppendOnlyList(const AppendOnlyList &) = delete;
    AppendOnlyList &operator=(const AppendOnlyList &) = delete;

    ~AppendOnlyList()
    {
        for (Node *node = first_.load(minstd::memory_order_acquire); node != nullptr;)
        {
            Node *const next = node->next_.load(minstd::memory_order_acquire);

            dynamic_delete(node);
            node = next;
        }
    }

    //  The first element that 'matches', or else a new one made from 'args', at the end.  No two tasks add elements that match each other.

    template <typename Matches, typename... Args>
    minstd::optional<Entry> FindOrAppend(Matches &&matches, Args &&...args)
    {
        minstd::unique_ptr<Node> added;
        minstd::reference_wrapper<minstd::atomic<Node *>> link(first_);
        uint32_t index = 0;

        for (;;)
        {
            Node *node = link.get().load(minstd::memory_order_acquire);

            if (node == nullptr)
            {
                if (!added)
                {
                    added = dynamic_new<Node>(args...);

                    if (!added)
                    {
                        return minstd::nullopt;
                    }
                }

                added->index_ = index;

                if (link.get().compare_exchange_strong(node, added.get(), minstd::memory_order_acq_rel))
                {
                    Node &published = *added.release();

                    return Entry{.index_ = index, .value_ = published.value_};
                }

                //  Another task was first, and 'node' is what it added.
            }

            if (matches(static_cast<const T &>(node->value_)))
            {
                return Entry{.index_ = node->index_, .value_ = node->value_};
            }

            link = minstd::reference_wrapper<minstd::atomic<Node *>>(node->next_);
            index = node->index_ + 1;
        }
    }

    template <typename... Args>
    minstd::optional<Entry> Append(Args &&...args)
    {
        return FindOrAppend([](const T &) { return false; }, minstd::forward<Args>(args)...);
    }

    minstd::optional<minstd::reference_wrapper<T>> At(uint32_t index) const
    {
        minstd::optional<minstd::reference_wrapper<T>> found;

        ForEach([&found, index](uint32_t at, T &value)
                {
                    if (at == index)
                    {
                        found = minstd::reference_wrapper<T>(value);
                    }

                    return at != index;
                });

        return found;
    }

    uint32_t Size() const
    {
        uint32_t size = 0;

        ForEach([&size](uint32_t, T &)
                {
                    size++;
                    return true;
                });

        return size;
    }

    //  'action'(index, element) in the order they were added, until it returns false, which this then does too.

    template <typename Action>
    bool ForEach(Action &&action) const
    {
        for (Node *node = first_.load(minstd::memory_order_acquire); node != nullptr; node = node->next_.load(minstd::memory_order_acquire))
        {
            if (!action(node->index_, node->value_))
            {
                return false;
            }
        }

        return true;
    }

private:
    minstd::atomic<Node *> first_{nullptr};
};
