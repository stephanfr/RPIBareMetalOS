// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "bytes.h"

namespace minimalcrypto::detail
{
    //  Working storage for secrets, wiped at the end of its scope.

    template <typename T>
    struct wiped
    {
        wiped() = default;

        wiped(const wiped &) = delete;
        wiped &operator=(const wiped &) = delete;

        ~wiped()
        {
            byte_region(reinterpret_cast<uint8_t *>(&value_), sizeof(T)).clear();
        }

        T *operator->() noexcept
        {
            return &value_;
        }

        T value_;
    };
} // namespace minimalcrypto::detail
