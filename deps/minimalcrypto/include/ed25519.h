// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "bytes.h"

namespace minimalcrypto
{
    using ed25519_public_key = public_bytes<32, struct ed25519_public_key_purpose>;
    using ed25519_signature = public_bytes<64, struct ed25519_signature_purpose>;

    //  Whether 'signature' is the key's for this message (RFC 8032).  Strict: a scalar that isn't reduced or a key that isn't
    //      in its one canonical encoding is refused, so a signature can't be reworked into another valid one.  A small-order
    //      key is refused too: anyone can sign for one, and an all-zero key is one.
    //
    //      Its time depends on all three, so none may be secret.

    [[nodiscard]] bool verify(const ed25519_public_key &key, byte_view message, const ed25519_signature &signature) noexcept;
} // namespace minimalcrypto
