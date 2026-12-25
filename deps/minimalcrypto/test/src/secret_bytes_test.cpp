// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "chacha20.h"
#include "ed25519_key_pair.h"
#include "poly1305.h"
#include "random_generator.h"
#include "secret_bytes.h"
#include "sha2.h"
#include "x25519.h"

#include <utility>

namespace
{
    using namespace minimalcrypto;

    using test_secret = secret_bytes<16, struct test_purpose>;
    using other_secret = secret_bytes<16, struct other_purpose>;

    constexpr char SECRET[] = "a1b2c3d4e5f60718293a4b5c6d7e8f90";

    //  Holds a T without destroying it, so its bytes can be read once a test has.

    template <typename T>
    union undestroyed
    {
        template <typename MAKE>
        explicit undestroyed(MAKE make)
            : object_(make())
        {
        }

        ~undestroyed()
        {
        }

        T object_;
    };

    //  How many bytes of the T that 'make' returns aren't zero once 'use' has used it and it is destroyed.

    template <typename MAKE, typename USE>
    size_t BytesLeftBehind(MAKE make, USE use)
    {
        using object_type = decltype(make());

        undestroyed<object_type> holder(make);

        use(holder.object_);
        holder.object_.~object_type();

        //  To the compiler the object's bytes mean nothing now, so it mustn't see that these are the same ones.

        const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&holder);
        __asm__ volatile("" : "+r"(bytes) : : "memory");

        size_t left = 0;

        for (size_t i = 0; i < sizeof(holder); i++)
        {
            left += (bytes[i] != 0) ? 1 : 0;
        }

        return left;
    }

    chacha20_key CountingKey()
    {
        return from_hex<chacha20_key>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(SecretBytesTests)
    {};

    TEST_GROUP(WipingTests)
    {};
#pragma GCC diagnostic pop

    TEST(SecretBytesTests, OnlyTheRightLengthConverts)
    {
        CHECK_TRUE(test_secret::from_bytes(hex(SECRET)).has_value());
        CHECK_EQUAL(static_cast<int>(bytes_result_code::WRONG_LENGTH), static_cast<int>(test_secret::from_bytes(hex("a1b2")).result_code()));
    }

    TEST(SecretBytesTests, MovingWipesTheSource)
    {
        test_secret first = from_hex<test_secret>(SECRET);
        test_secret second(minstd::move(first));

        CHECK_BYTES("00000000000000000000000000000000", first.expose());
        CHECK_BYTES(SECRET, second.expose());

        first = minstd::move(second);

        CHECK_BYTES(SECRET, first.expose());
        CHECK_BYTES("00000000000000000000000000000000", second.expose());

        test_secret &same = first;
        first = minstd::move(same);
        CHECK_BYTES(SECRET, first.expose());
    }

    TEST(SecretBytesTests, ASecretCanBePutToAnotherPurpose)
    {
        const test_secret secret = from_hex<test_secret>(SECRET);

        CHECK_SECRET(SECRET, other_secret(secret));
    }

    TEST(WipingTests, SecretsAreGoneWhenDestroyed)
    {
        CHECK_EQUAL(0u, BytesLeftBehind([]() { return from_hex<test_secret>(SECRET); }, [](const test_secret &) {}));
    }

    //  What is left is only the count of bytes used, or a public key.

    TEST(WipingTests, WorkingStateIsGoneWhenDestroyed)
    {
        uint8_t bytes[5] = {};
        const byte_region region(bytes);

        CHECK_TRUE(BytesLeftBehind([]() { return sha256(); }, [](sha256 &hash) { hash.update(hex(SECRET)); }) <= 1);
        CHECK_TRUE(BytesLeftBehind([]() { return sha512(); }, [](sha512 &hash) { hash.update(hex(SECRET)); }) <= 1);

        CHECK_TRUE(BytesLeftBehind([]() { return chacha20(CountingKey(), chacha20_nonce({9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9})); },
                                   [&region](chacha20 &cipher) { cipher.apply(region); }) <= 1);
        CHECK_TRUE(BytesLeftBehind([]() { return poly1305(poly1305_key(CountingKey())); },
                                   [](poly1305 &authenticator) { authenticator.update(hex(SECRET)).update(hex("0102")); }) <= 1);
        CHECK_TRUE(BytesLeftBehind([]() { return random_generator(random_seed(CountingKey())); },
                                   [&region](random_generator &random) { random.fill(region); }) <= 1);

        CHECK_TRUE(BytesLeftBehind([]() { return x25519_private_key(x25519_scalar(CountingKey())); }, [](x25519_private_key &) {}) <= 32);
        CHECK_TRUE(BytesLeftBehind([]() { return ed25519_key_pair::from_seed(ed25519_seed(CountingKey())); }, [](ed25519_key_pair &) {}) <= 32);
    }
} // namespace
