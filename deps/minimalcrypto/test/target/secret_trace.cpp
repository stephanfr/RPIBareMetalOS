// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Does everything the library does with secrets, made from the 32 bytes on standard input.  check_trace.sh compares the
//      instructions it runs for one secret with those for others.  LEAK_ON_PURPOSE adds a branch it must notice.

#include "../secrets/secret_operations.h"
#include "target_support.h"

//  Stands in for the library's, whose time may depend on a signature, as that is public.

bool minimalcrypto::verify(const ed25519_public_key &, byte_view, const ed25519_signature &) noexcept
{
    return true;
}

extern "C" [[noreturn]] void _start()
{
    uint8_t secret[minimalcrypto::SECRET_SIZE];

    if (!target::read(secret))
    {
        target::exit(1);
    }

#ifdef LEAK_ON_PURPOSE
    if (secret[0] == 0)
    {
        __asm__ volatile("nop");
    }
#endif

    (void)minimalcrypto::opaque(minimalcrypto::use_secrets(secret));
    target::exit(0);
}
