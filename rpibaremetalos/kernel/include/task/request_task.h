// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "services/uuid.h"
#include "synchronization.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/runnable.h"
#include "task/tasks.h"
#include "task/wait_queue.h"
#include "uapi/management.h"

namespace task
{
    //  Carries out a program's requests, one at a time, on a task of its own, where they may wait as the program's system call may
    //      not.  The program is told of the end with EVENT_COMMAND_FINISHED.  A request goes on if its program exits.

    template <typename Request>
    class RequestTask : public Runnable
    {
    public:
        //  False if one is running.

        bool Start(const Request &request, const UUID &asker)
        {
            {
                Guard guard(lock_);

                if (running_)
                {
                    return false;
                }

                running_ = true;
                asker_ = asker;
                request_ = request;
            }

            doorbell_.Ring();

            return true;
        }

        bool Running()
        {
            Guard guard(lock_);

            return running_;
        }

        //  If one is, 'asker' is told of its end, in place of the program that would have been.

        bool Running(const UUID &asker)
        {
            Guard guard(lock_);

            if (running_)
            {
                asker_ = asker;
            }

            return running_;
        }

        void Run() override
        {
            for (;;)
            {
                doorbell_.Wait(WaitReason::EVENT);

                if (Running())
                {
                    Perform(request_);
                    RaiseProcessEvents(Finish(), EVENT_COMMAND_FINISHED);
                }
            }
        }

    protected:
        ~RequestTask() = default;

    private:
        class Guard
        {
        public:
            explicit Guard(SpinLock &lock)
                : lock_(lock)
            {
                lock_.Lock();
            }

            ~Guard()
            {
                lock_.Unlock();
            }

            Guard(const Guard &) = delete;
            Guard &operator=(const Guard &) = delete;

        private:
            KernelWaitPolicy::IRQGuard irqs_;
            SpinLock &lock_;
        };

        IODoorbell doorbell_;

        SpinLock lock_;
        bool running_ = false;
        UUID asker_;

        Request request_;               //  the task's while running_

        UUID Finish()
        {
            Guard guard(lock_);

            running_ = false;

            return asker_;
        }

        virtual void Perform(Request &request) = 0;
    };
} // namespace task
