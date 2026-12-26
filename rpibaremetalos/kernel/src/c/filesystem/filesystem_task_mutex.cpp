// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "filesystem/filesystem_lock.h"

#include "heaps.h"

#include "task/mutex.h"

namespace filesystems
{
    namespace
    {
        class KernelTaskMutex : public TaskMutex
        {
        public:
            void lock() override
            {
                mutex_.Lock();
            }

            bool try_lock() override
            {
                return mutex_.TryLock();
            }

            void unlock() override
            {
                mutex_.Unlock();
            }

        private:
            task::Mutex mutex_;
        };
    }

    minstd::unique_ptr<TaskMutex> MakeTaskMutex()
    {
        return make_dynamic_unique<KernelTaskMutex, TaskMutex>();
    }
} // namespace filesystems
