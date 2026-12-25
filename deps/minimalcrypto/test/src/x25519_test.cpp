// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "x25519.h"

#include "../vectors/wycheproof_x25519.h"

namespace
{
    using namespace minimalcrypto;

    x25519_private_key PrivateKey(const char *scalar)
    {
        return x25519_private_key(from_hex<x25519_scalar>(scalar));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(X25519Tests)
    {};
#pragma GCC diagnostic pop

    //  RFC 7748, sections 5.2 and 6.1.

    TEST(X25519Tests, PublishedKeysAndSecretsMatch)
    {
        CHECK_SECRET("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552",
                     PrivateKey("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4").agree(from_hex<x25519_public_key>("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c")).value());

        CHECK_SECRET("95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957",
                     PrivateKey("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d").agree(from_hex<x25519_public_key>("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493")).value());

        //  The base point times 9, and Bob's key.

        CHECK_BYTES("422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079",
                    PrivateKey("0900000000000000000000000000000000000000000000000000000000000000").public_key());
        CHECK_BYTES("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f",
                    PrivateKey("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb").public_key());
    }

    //  RFC 7748, section 5.2: each result is the next scalar, and that scalar the next point.  `make soak` does 1,000,000.

#ifdef X25519_MILLION_ITERATIONS
    constexpr uint32_t ITERATIONS = 1000000;
    constexpr char ITERATED[] = "7c3911e0ab2586fd864497297e575e6f3bc601c0883c30df5f4dd2d24f665424";
#else
    constexpr uint32_t ITERATIONS = 1000;
    constexpr char ITERATED[] = "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51";
#endif

    TEST(X25519Tests, IteratingReachesThePublishedResult)
    {
        hex scalar("0900000000000000000000000000000000000000000000000000000000000000");
        hex point("0900000000000000000000000000000000000000000000000000000000000000");

        for (uint32_t i = 0; i < ITERATIONS; i++)
        {
            const x25519_shared_secret result = x25519_private_key(x25519_scalar::from_bytes(scalar).value()).agree(x25519_public_key::from_bytes(point).value()).value();

            point.region().put(scalar);
            scalar.region().put(result.expose());
        }

        CHECK_BYTES(ITERATED, scalar);
    }

    TEST(X25519Tests, WycheproofSecretsMatchOrAreRefused)
    {
        for (const wycheproof_x25519 &test : WYCHEPROOF_X25519)
        {
            const x25519_private_key::agree_result shared = PrivateKey(test.private_).agree(from_hex<x25519_public_key>(test.public_));

            CHECK_EQUAL_TEXT(test.valid_, shared.has_value(), test.comment_);

            if (shared.has_value())
            {
                CHECK_BYTES(test.shared_, shared->expose());
            }
            else
            {
                CHECK_EQUAL(static_cast<int>(x25519_result_code::BAD_PUBLIC_KEY), static_cast<int>(shared.result_code()));
            }
        }
    }

    TEST(X25519Tests, KeysOfOneGeneratorDifferAndAgree)
    {
        random_generator random(from_hex<random_seed>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"));
        const x25519_private_key first(random);
        const x25519_private_key second(random);

        CHECK_FALSE(first.public_key() == second.public_key());

        const x25519_shared_secret shared = first.agree(second.public_key()).value();
        const x25519_shared_secret other = second.agree(first.public_key()).value();

        MEMCMP_EQUAL(shared.expose().data(), other.expose().data(), 32);
    }
} // namespace
