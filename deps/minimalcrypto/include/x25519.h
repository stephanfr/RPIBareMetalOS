// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <result>

#include "bytes.h"
#include "random_generator.h"
#include "secret_bytes.h"

namespace minimalcrypto
{
    using x25519_public_key = public_bytes<32, struct x25519_public_key_purpose>;
    using x25519_scalar = secret_bytes<32, struct x25519_scalar_purpose>;

    //  Hash it before use: its bits aren't evenly random.

    using x25519_shared_secret = secret_bytes<32, struct x25519_shared_secret_purpose>;

    enum class x25519_result_code : uint32_t
    {
        SUCCESS = 0,
        BAD_PUBLIC_KEY,         //  one of the few that give everyone the same secret, zero
    };

    //  One side of a key exchange (RFC 7748), in a time that doesn't depend on the key:
    //
    //      const x25519_private_key ephemeral(random);
    //      send(ephemeral.public_key());
    //      const x25519_private_key::agree_result shared = ephemeral.agree(their_key);

    class x25519_private_key
    {
    public:
        using agree_result = minstd::value_result<x25519_result_code, x25519_shared_secret>;

        explicit x25519_private_key(random_generator &random) noexcept;
        explicit x25519_private_key(x25519_scalar &&scalar) noexcept;

        const x25519_public_key &public_key() const noexcept
        {
            return public_key_;
        }

        agree_result agree(const x25519_public_key &other) const noexcept;

    private:
        x25519_scalar scalar_;
        x25519_public_key public_key_;
    };
} // namespace minimalcrypto
