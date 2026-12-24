// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Ed25519 signature checking (RFC 8032).  Everything it handles is public, so its time depends on its input: never use
//      any of it with a secret.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define ED25519_PUBLIC_KEY_SIZE 32
#define ED25519_SIGNATURE_SIZE 64

    //  1 when 'signature' is the key's for this message, else 0.  Strict: a scalar that isn't reduced or a point that
    //      isn't in its one canonical encoding is refused, so a signature can't be reworked into another valid one.
    //      A small-order key is refused too: anyone can sign for one, and an all-zero key is one.

    uint32_t Ed25519Verify(const uint8_t signature[ED25519_SIGNATURE_SIZE], const uint8_t public_key[ED25519_PUBLIC_KEY_SIZE],
                           const uint8_t *message, size_t size);

#ifdef __cplusplus
}
#endif
