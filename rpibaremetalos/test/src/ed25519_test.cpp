// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "ed25519.h"

#include <string.h>

#include <initializer_list>

namespace
{
    struct Bytes
    {
        uint8_t data_[128] = {};
        size_t size_ = 0;
    };

    Bytes FromHex(const char *text)
    {
        const auto digit = [](char c) -> uint8_t { return static_cast<uint8_t>((c <= '9') ? c - '0' : c - 'a' + 10); };

        Bytes bytes;

        for (; text[2 * bytes.size_] != 0; bytes.size_++)
        {
            bytes.data_[bytes.size_] = static_cast<uint8_t>((digit(text[2 * bytes.size_]) << 4) | digit(text[(2 * bytes.size_) + 1]));
        }

        return bytes;
    }

    struct SignedMessage
    {
        const char *name_;
        const char *public_key_;
        const char *message_;
        const char *signature_;
    };

    //  RFC 8032, section 7.1.

    constexpr SignedMessage RFC_8032[] = {
            {"1",
             "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
             "",
             "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
             "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
            {"2",
             "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
             "72",
             "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
             "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
            {"3",
             "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
             "af82",
             "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
             "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
            {"SHA(abc)",
             "ec172b93ad5e563bf4932c70e1245034c35467ef2efd4d64ebf819683467e2bf",
             "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
             "dc2a4459e7369633a52b1bf277839a00201009a3efbf3ecb69bea2186c26b589"
             "09351fc9ac90b3ecfdfbc7c66431e0303dca179c138ac17ad9bef1177331a704"}};

    uint32_t Verify(const char *public_key, const char *message, const char *signature)
    {
        const Bytes message_bytes = FromHex(message);

        return Ed25519Verify(FromHex(signature).data_, FromHex(public_key).data_, message_bytes.data_, message_bytes.size_);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(Ed25519Tests)
    {};
#pragma GCC diagnostic pop

    TEST(Ed25519Tests, PublishedSignaturesVerify)
    {
        for (const SignedMessage &signed_message : RFC_8032)
        {
            CHECK_EQUAL_TEXT(1u, Verify(signed_message.public_key_, signed_message.message_, signed_message.signature_), signed_message.name_);
        }
    }

    TEST(Ed25519Tests, AFlippedBitAnywhereIsRefused)
    {
        const SignedMessage &original = RFC_8032[3];
        Bytes signature = FromHex(original.signature_);
        Bytes public_key = FromHex(original.public_key_);
        Bytes message = FromHex(original.message_);

        for (Bytes *flipped : {&signature, &public_key, &message})
        {
            for (size_t bit = 0; bit < 8 * flipped->size_; bit++)
            {
                flipped->data_[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
                CHECK_EQUAL(0u, Ed25519Verify(signature.data_, public_key.data_, message.data_, message.size_));
                flipped->data_[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
            }
        }

        CHECK_EQUAL(0u, Ed25519Verify(signature.data_, public_key.data_, message.data_, message.size_ - 1));
        CHECK_EQUAL(1u, Ed25519Verify(signature.data_, public_key.data_, message.data_, message.size_));
    }

    //  S plus the group order satisfies the same equation.

    TEST(Ed25519Tests, AScalarThatIsNotReducedIsRefused)
    {
        const Bytes order = FromHex("edd3f55c1a631258d69cf7a2def9de1400000000000000000000000000000010");

        for (const SignedMessage &signed_message : RFC_8032)
        {
            Bytes signature = FromHex(signed_message.signature_);
            const Bytes message = FromHex(signed_message.message_);
            uint32_t carry = 0;

            for (size_t i = 0; i < 32; i++)
            {
                carry += static_cast<uint32_t>(signature.data_[32 + i]) + order.data_[i];
                signature.data_[32 + i] = static_cast<uint8_t>(carry);
                carry >>= 8;
            }

            CHECK_EQUAL_TEXT(0u, Ed25519Verify(signature.data_, FromHex(signed_message.public_key_).data_, message.data_, message.size_), signed_message.name_);
        }
    }

    //  With R and S both encoding "nothing", some message verifies under any of these keys if they are let through.

    TEST(Ed25519Tests, KeysAnyoneCanSignForAreRefused)
    {
        constexpr char NEUTRAL[] = "0100000000000000000000000000000000000000000000000000000000000000";
        constexpr char ALL_ZERO[] = "0000000000000000000000000000000000000000000000000000000000000000";
        constexpr char ORDER_2[] = "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f";
        constexpr char ORDER_8[] = "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05";
        constexpr char SIGNATURE[] = "01000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000";

        for (const char *public_key : {NEUTRAL, ALL_ZERO, ORDER_2, ORDER_8})
        {
            for (char last = '0'; last <= '9'; last++)
            {
                const char message[] = {'0', last, 0};

                CHECK_EQUAL_TEXT(0u, Verify(public_key, message, SIGNATURE), public_key);
            }
        }
    }

    //  p, p + 1 (which is 1 again), y = 1 with the sign of an x that is 0, and a y with no x on the curve.

    TEST(Ed25519Tests, KeysThatEncodeNoPointAreRefused)
    {
        const SignedMessage &original = RFC_8032[0];

        for (const char *public_key : {"edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                                       "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                                       "0100000000000000000000000000000000000000000000000000000000000080",
                                       "0200000000000000000000000000000000000000000000000000000000000000"})
        {
            CHECK_EQUAL_TEXT(0u, Verify(public_key, original.message_, original.signature_), public_key);
        }
    }
} // namespace
