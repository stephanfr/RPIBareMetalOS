// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <result>

#include "bytes.h"
#include "ed25519.h"
#include "secret_bytes.h"

namespace minimalcrypto
{
    //  What a private key is stored as.

    using ed25519_seed = secret_bytes<32, struct ed25519_seed_purpose>;

    enum class ed25519_sign_result_code : uint32_t
    {
        SUCCESS = 0,
        FAULT,          //  the signature came out wrong, so memory or the processor isn't to be trusted
    };

    //  Signs (RFC 8032), in a time that doesn't depend on the key:
    //
    //      const ed25519_key_pair host_key = ed25519_key_pair::from_seed(seed);
    //      const ed25519_key_pair::sign_result signature = host_key.sign(exchange_hash);

    class ed25519_key_pair
    {
    public:
        using sign_result = minstd::value_result<ed25519_sign_result_code, ed25519_signature>;

        //  Derives the public key, which can't be given: signing with another's gives the private one away.

        static ed25519_key_pair from_seed(const ed25519_seed &seed) noexcept;

        ed25519_key_pair(const ed25519_key_pair &) = delete;
        ed25519_key_pair &operator=(const ed25519_key_pair &) = delete;

        const ed25519_public_key &public_key() const noexcept
        {
            return public_key_;
        }

        //  Checks the signature before giving it out: a faulty one can give the key away.

        sign_result sign(byte_view message) const noexcept;

    private:
        using secret_half = secret_bytes<32, ed25519_key_pair>;

        struct halves;

        explicit ed25519_key_pair(const halves &expanded) noexcept;

        secret_half scalar_;
        secret_half prefix_;
        ed25519_public_key public_key_;
    };
} // namespace minimalcrypto
