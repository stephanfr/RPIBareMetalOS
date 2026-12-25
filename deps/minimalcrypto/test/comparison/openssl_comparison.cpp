// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Compares the library with OpenSSL on random inputs, as a rare carry bug can pass every published vector:
//
//      openssl_comparison [ROUNDS [SEED]]
//
//  A quarter of the inputs are made mostly of 00 and ff bytes, which carry the furthest.

#include <openssl/evp.h>
#include <openssl/params.h>

#include <cstdio>
#include <cstdlib>

#include "minimalcrypto.h"

namespace
{
    using namespace minimalcrypto;

    constexpr size_t MAX_MESSAGE = 300;

    struct failure_counts
    {
        uint64_t sha256_ = 0;
        uint64_t sha512_ = 0;
        uint64_t chacha20_ = 0;
        uint64_t poly1305_ = 0;
        uint64_t x25519_ = 0;
        uint64_t public_keys_ = 0;
        uint64_t signatures_ = 0;
        uint64_t verdicts_ = 0;

        uint64_t total() const
        {
            return sha256_ + sha512_ + chacha20_ + poly1305_ + x25519_ + public_keys_ + signatures_ + verdicts_;
        }
    };

    void Require(bool condition, const char *what)
    {
        if (!condition)
        {
            printf("OpenSSL failed: %s\n", what);
            exit(2);
        }
    }

    template <size_t SIZE>
    bool Same(const uint8_t (&expected)[SIZE], byte_view bytes)
    {
        uint32_t difference = (bytes.length() == SIZE) ? 0 : 1;

        for (size_t i = 0; i < SIZE; i++)
        {
            difference |= expected[i] ^ bytes[i];
        }

        return difference == 0;
    }

    class inputs
    {
    public:
        explicit inputs(uint64_t seed)
            : random_(Seed(seed))
        {
        }

        void fill(byte_region bytes)
        {
            random_.fill(bytes);

            if ((byte() & 3) == 0)
            {
                for (size_t i = 0; i < bytes.length(); i++)
                {
                    const uint8_t choice = byte();

                    if (choice < 240)
                    {
                        const uint8_t extreme = ((choice & 1) != 0) ? 0xFF : 0;
                        bytes.subregion(i, 1).put(byte_view(&extreme, 1));
                    }
                }
            }
        }

        uint8_t byte()
        {
            uint8_t value;
            random_.fill(byte_region(&value, 1));
            return value;
        }

        size_t length()
        {
            return ((static_cast<size_t>(byte()) << 8) | byte()) % (MAX_MESSAGE + 1);
        }

    private:
        static random_seed Seed(uint64_t seed)
        {
            uint8_t bytes[32] = {};

            for (size_t i = 0; i < 8; i++)
            {
                bytes[i] = static_cast<uint8_t>(seed >> (8 * i));
            }

            return random_seed(bytes);
        }

        random_generator random_;
    };

    void CompareHashes(byte_view message, failure_counts &failures)
    {
        uint8_t digest256[32];
        uint8_t digest512[64];

        Require(EVP_Digest(message.data(), message.length(), digest256, nullptr, EVP_sha256(), nullptr) == 1, "SHA-256");
        Require(EVP_Digest(message.data(), message.length(), digest512, nullptr, EVP_sha512(), nullptr) == 1, "SHA-512");

        failures.sha256_ += Same(digest256, sha256().update(message).finish()) ? 0 : 1;
        failures.sha512_ += Same(digest512, sha512().update(message).finish()) ? 0 : 1;
    }

    void CompareCiphers(const uint8_t (&key)[32], byte_view message, inputs &random, EVP_CIPHER_CTX *cipher, EVP_MAC_CTX *mac, failure_counts &failures)
    {
        uint8_t counter_and_nonce[16];
        uint8_t expected[MAX_MESSAGE];
        uint8_t actual[MAX_MESSAGE];
        int written = 0;

        random.fill(byte_region(counter_and_nonce));
        counter_and_nonce[3] = 0;

        Require(EVP_EncryptInit_ex(cipher, EVP_chacha20(), nullptr, key, counter_and_nonce) == 1, "ChaCha20");
        Require(EVP_EncryptUpdate(cipher, expected, &written, message.data(), static_cast<int>(message.length())) == 1, "ChaCha20");

        const byte_region mine = byte_region(actual).subregion(0, message.length());
        const byte_view nonce(counter_and_nonce);

        mine.put(message);
        chacha20(chacha20_key(key), chacha20_nonce::from_bytes(nonce.subview(4)).value(), nonce.le32(0)).apply(mine);

        for (size_t i = 0; i < message.length(); i++)
        {
            if (expected[i] != actual[i])
            {
                failures.chacha20_++;
                break;
            }
        }

        uint8_t tag[16];
        size_t tag_length = 0;

        Require(EVP_MAC_init(mac, key, sizeof(key), nullptr) == 1, "Poly1305");
        Require(EVP_MAC_update(mac, message.data(), message.length()) == 1, "Poly1305");
        Require(EVP_MAC_final(mac, tag, &tag_length, sizeof(tag)) == 1, "Poly1305");

        failures.poly1305_ += Same(tag, poly1305(poly1305_key(key)).update(message).finish()) ? 0 : 1;
    }

    void CompareExchanges(const uint8_t (&scalar)[32], const uint8_t (&point)[32], failure_counts &failures)
    {
        EVP_PKEY *const private_key = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, scalar, sizeof(scalar));
        EVP_PKEY *const other_key = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, point, sizeof(point));
        EVP_PKEY_CTX *const context = EVP_PKEY_CTX_new(private_key, nullptr);

        uint8_t public_key[32];
        uint8_t shared[32];
        size_t public_length = sizeof(public_key);
        size_t shared_length = sizeof(shared);

        Require(EVP_PKEY_get_raw_public_key(private_key, public_key, &public_length) == 1, "X25519");
        Require((EVP_PKEY_derive_init(context) == 1) && (EVP_PKEY_derive_set_peer_ex(context, other_key, 0) == 1), "X25519");

        const bool accepted = EVP_PKEY_derive(context, shared, &shared_length) == 1;

        const x25519_private_key mine{x25519_scalar(scalar)};
        const x25519_private_key::agree_result agreed = mine.agree(x25519_public_key(point));

        failures.public_keys_ += Same(public_key, mine.public_key()) ? 0 : 1;
        failures.x25519_ += ((agreed.has_value() == accepted) && (!accepted || Same(shared, agreed->expose()))) ? 0 : 1;

        EVP_PKEY_CTX_free(context);
        EVP_PKEY_free(other_key);
        EVP_PKEY_free(private_key);
    }

    bool OpensslVerifies(const uint8_t (&key)[32], byte_view message, byte_view signature)
    {
        EVP_PKEY *const public_key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, key, sizeof(key));
        EVP_MD_CTX *const context = EVP_MD_CTX_new();

        Require((public_key != nullptr) && (EVP_DigestVerifyInit(context, nullptr, nullptr, nullptr, public_key) == 1), "Ed25519");

        const bool verifies = EVP_DigestVerify(context, signature.data(), signature.length(), message.data(), message.length()) == 1;

        EVP_MD_CTX_free(context);
        EVP_PKEY_free(public_key);

        return verifies;
    }

    void CompareSignatures(const uint8_t (&seed)[32], byte_view message, inputs &random, failure_counts &failures)
    {
        EVP_PKEY *const private_key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed, sizeof(seed));
        EVP_MD_CTX *const context = EVP_MD_CTX_new();

        uint8_t key[32];
        uint8_t signature[64];
        size_t key_length = sizeof(key);
        size_t signature_length = sizeof(signature);

        Require(EVP_PKEY_get_raw_public_key(private_key, key, &key_length) == 1, "Ed25519");
        Require(EVP_DigestSignInit(context, nullptr, nullptr, nullptr, private_key) == 1, "Ed25519");
        Require(EVP_DigestSign(context, signature, &signature_length, message.data(), message.length()) == 1, "Ed25519");

        EVP_MD_CTX_free(context);
        EVP_PKEY_free(private_key);

        const ed25519_key_pair mine = ed25519_key_pair::from_seed(ed25519_seed(seed));
        const ed25519_key_pair::sign_result signed_message = mine.sign(message);

        failures.public_keys_ += Same(key, mine.public_key()) ? 0 : 1;
        failures.signatures_ += (signed_message.has_value() && Same(signature, *signed_message)) ? 0 : 1;

        //  Then with a bit flipped in the signature or the key, or neither.

        const uint8_t choice = random.byte();
        const uint8_t where = random.byte();

        if (choice < 100)
        {
            signature[where % 64] ^= static_cast<uint8_t>(1 << (choice % 8));
        }
        else if (choice < 200)
        {
            key[where % 32] ^= static_cast<uint8_t>(1 << (choice % 8));
        }

        failures.verdicts_ += (verify(ed25519_public_key(key), message, ed25519_signature(signature)) == OpensslVerifies(key, message, signature)) ? 0 : 1;
    }
} // namespace

int main(int argc, char **argv)
{
    const uint64_t rounds = (argc > 1) ? strtoull(argv[1], nullptr, 10) : 10000;
    const uint64_t seed = (argc > 2) ? strtoull(argv[2], nullptr, 10) : 1;

    inputs random(seed);
    failure_counts failures;

    EVP_CIPHER_CTX *const cipher = EVP_CIPHER_CTX_new();
    EVP_MAC *const poly1305_mac = EVP_MAC_fetch(nullptr, "POLY1305", nullptr);
    EVP_MAC_CTX *const mac = EVP_MAC_CTX_new(poly1305_mac);

    Require((cipher != nullptr) && (mac != nullptr), "set-up");

    for (uint64_t round = 0; round < rounds; round++)
    {
        uint8_t key[32];
        uint8_t point[32];
        uint8_t bytes[MAX_MESSAGE];

        random.fill(byte_region(key));
        random.fill(byte_region(point));
        random.fill(byte_region(bytes));

        const byte_view message = byte_view(bytes).first(random.length());

        CompareHashes(message, failures);
        CompareCiphers(key, message, random, cipher, mac, failures);
        CompareExchanges(key, point, failures);
        CompareSignatures(key, message, random, failures);
    }

    EVP_MAC_CTX_free(mac);
    EVP_MAC_free(poly1305_mac);
    EVP_CIPHER_CTX_free(cipher);

    printf("%llu rounds from seed %llu: %llu differences from OpenSSL\n", static_cast<unsigned long long>(rounds),
           static_cast<unsigned long long>(seed), static_cast<unsigned long long>(failures.total()));

    if (failures.total() != 0)
    {
        printf("SHA-256 %llu, SHA-512 %llu, ChaCha20 %llu, Poly1305 %llu, X25519 %llu, public keys %llu, signatures %llu, verify %llu\n",
               static_cast<unsigned long long>(failures.sha256_), static_cast<unsigned long long>(failures.sha512_),
               static_cast<unsigned long long>(failures.chacha20_), static_cast<unsigned long long>(failures.poly1305_),
               static_cast<unsigned long long>(failures.x25519_), static_cast<unsigned long long>(failures.public_keys_),
               static_cast<unsigned long long>(failures.signatures_), static_cast<unsigned long long>(failures.verdicts_));
    }

    return (failures.total() == 0) ? 0 : 1;
}
