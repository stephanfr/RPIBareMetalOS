// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "minimalcrypto.h"

namespace minimalcrypto
{
    constexpr size_t SECRET_SIZE = 32;
    constexpr size_t SECRET_MESSAGE_SIZE = 100;

    //  Does everything the library does with secrets, all made from 'secret'.  Returns a byte that depends on all of it.

    inline uint8_t use_secrets(const uint8_t (&secret)[SECRET_SIZE]) noexcept
    {
        uint8_t message[SECRET_MESSAGE_SIZE];
        uint8_t mixed = 0;

        const auto mix = [&mixed](byte_view bytes) {
            for (size_t i = 0; i < bytes.length(); i++)
            {
                mixed ^= bytes[i];
            }
        };

        for (size_t i = 0; i < sizeof(message); i++)
        {
            message[i] = static_cast<uint8_t>(i);
        }

        //  A secret in the hash, as in a key derivation.

        const sha256::secret_digest_type derived = sha256().update(secret).update(message).finish_secret();
        const sha512::secret_digest_type derived_512 = sha512().update(secret).update(message).finish_secret();

        mix(derived.expose());
        mix(derived_512.expose());

        //  A secret message under a secret key.

        byte_region(message).put(secret);
        chacha20(chacha20_key(derived), chacha20_nonce({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})).apply(byte_region(message));

        const poly1305_tag tag = poly1305(poly1305_key(derived)).update(message).finish();

        mix(message);
        mix(tag);

        if (tag == poly1305_tag({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}))
        {
            mixed ^= 1;
        }

        random_generator random{random_seed(secret)};
        random.reseed(random_seed(derived));

        const x25519_private_key exchange_key(random);
        const x25519_private_key::agree_result shared = exchange_key.agree(x25519_public_key({9}));

        mix(exchange_key.public_key());

        if (shared.has_value())
        {
            mix(shared->expose());
        }

        const ed25519_key_pair pair = ed25519_key_pair::from_seed(ed25519_seed(secret));
        const uint8_t public_message[] = {1, 2, 3};
        const ed25519_key_pair::sign_result signature = pair.sign(public_message);

        mix(pair.public_key());

        if (signature.has_value())
        {
            mix(*signature);
        }

        return mixed;
    }
} // namespace minimalcrypto
