// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#ifdef MINIMALCRYPTO_CHECK_SECRETS
#include <valgrind/memcheck.h>
#endif

namespace minimalcrypto
{
    //  Hides a value from the optimizer, which could otherwise turn arithmetic on a secret back into a branch.

    template <typename WORD>
    inline WORD opaque(WORD value) noexcept
    {
        __asm__("" : "+r"(value));

        return value;
    }

    //  Marks where something made of a secret becomes public by design.  It does nothing, except in `make secrets`, which
    //      reports any branch on what is still secret.

    template <typename T>
    inline void declassify([[maybe_unused]] const T &value) noexcept
    {
#ifdef MINIMALCRYPTO_CHECK_SECRETS
        VALGRIND_MAKE_MEM_DEFINED(&value, sizeof(value));
#endif
    }
} // namespace minimalcrypto
