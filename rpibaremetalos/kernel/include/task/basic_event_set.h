// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <atomic>

#include "task/basic_wait_queue.h"
#include "uapi/channels.h"

namespace task
{
    //  A process's pending events, a bit each (uapi/channels.h).  Raise() is for any task or ISR; Wait() is for the process
    //      alone, and takes every event pending.  Policy is as for BasicWaitQueue.

    template <typename Policy>
    class BasicEventSet
    {
    private:
        using WaitQueue = BasicWaitQueue<Policy>;

    public:
        BasicEventSet() = default;

        BasicEventSet(const BasicEventSet &) = delete;
        BasicEventSet &operator=(const BasicEventSet &) = delete;

        void Raise(uint64_t events)
        {
            pending_.fetch_or(events, minstd::memory_order_acq_rel);
            waiters_.WakeAll();
        }

        //  0 if there are none.

        uint64_t Take()
        {
            return pending_.exchange(0, minstd::memory_order_acq_rel);
        }

        //  CHANNEL_SUCCESS with at least one event, or CHANNEL_TIMED_OUT or CHANNEL_INTERRUPTED.  deadline_ticks is 0 for none.

        int Wait(uint64_t deadline_ticks, uint64_t &events)
        {
            for (;;)
            {
                const auto outcome = waiters_.WaitOnce([this]() { return pending_.load(minstd::memory_order_acquire) != 0; }, WaitReason::CHANNEL,
                                                       deadline_ticks, WaitQueue::Position::TAIL);

                events = Take();

                if (events != 0)
                {
                    return CHANNEL_SUCCESS;
                }

                if (outcome == WaitQueue::Outcome::TIMED_OUT)
                {
                    return CHANNEL_TIMED_OUT;
                }

                if (outcome == WaitQueue::Outcome::INTERRUPTED)
                {
                    return CHANNEL_INTERRUPTED;
                }
            }
        }

    private:
        minstd::atomic<uint64_t> pending_{0};
        WaitQueue waiters_;
    };
} // namespace task
