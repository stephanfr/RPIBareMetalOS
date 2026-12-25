// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Mistakes with keys and secrets that must not compile.

#include "minimalcrypto.h"

using namespace minimalcrypto;

void misuse(const ed25519_public_key &key, const ed25519_signature &signature, byte_view message, const ed25519_seed &seed,
            const chacha20_key &cipher_key, const x25519_private_key &exchange_key, const ed25519_key_pair &pair)
{
    (void)verify(key, message, signature);
    (void)sha256().update(key).update(cipher_key.expose());
    (void)seed;
    (void)exchange_key;
    (void)pair;

#if CASE == 1   //  expect: invalid initialization of reference
    (void)verify(signature, message, key);
#endif

#if CASE == 2   //  expect: could not convert
    (void)verify(key, seed, signature);
#endif

#if CASE == 3   //  expect: use of deleted function
    const ed25519_seed copy(seed);
#endif

#if CASE == 4   //  expect: no match for 'operator=='
    (void)(seed == seed);
#endif

#if CASE == 5   //  expect: use of deleted function
    (void)random_seed({}).expose();
#endif

#if CASE == 6   //  expect: no known conversion for argument 1
    (void)poly1305(cipher_key);
#endif

#if CASE == 7   //  expect: cannot convert
    (void)exchange_key.agree(key);
#endif

#if CASE == 8   //  expect: cannot convert
    (void)sha256().update(seed);
#endif

#if CASE == 9   //  expect: ignoring return value
    verify(key, message, signature);
#endif

#if CASE == 10  //  expect: use of deleted function
    const ed25519_key_pair copy(pair);
#endif

#if CASE == 11  //  expect: use of deleted function
    const x25519_private_key copy(exchange_key);
#endif
}
