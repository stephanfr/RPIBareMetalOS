// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "ed25519.h"
#include "ed25519_key_pair.h"

#include "../vectors/wycheproof_ed25519.h"

namespace
{
    using namespace minimalcrypto;

    struct signed_message
    {
        const char *name_;
        const char *seed_;
        const char *public_key_;
        const char *message_;
        const char *signature_;
    };

    //  RFC 8032, section 7.1.

    constexpr signed_message RFC_8032[] = {
        {"1",
         "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
         "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
         "",
         "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
        {"2",
         "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
         "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
         "72",
         "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
        {"3",
         "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
         "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
         "af82",
         "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
        {"SHA(abc)",
         "833fe62409237b9d62ec77587520911e9a759cec1d19755b7da901b96dca3d42",
         "ec172b93ad5e563bf4932c70e1245034c35467ef2efd4d64ebf819683467e2bf",
         "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
         "dc2a4459e7369633a52b1bf277839a00201009a3efbf3ecb69bea2186c26b58909351fc9ac90b3ecfdfbc7c66431e0303dca179c138ac17ad9bef1177331a704"}};

    bool Verifies(byte_view public_key, byte_view message, byte_view signature)
    {
        return verify(ed25519_public_key::from_bytes(public_key).value(), message, ed25519_signature::from_bytes(signature).value());
    }

    bool HasFlag(const char *flags, const char *flag)
    {
        return SimpleString(flags).contains(flag);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(Ed25519VerifyTests)
    {};

    TEST_GROUP(Ed25519SignTests)
    {};
#pragma GCC diagnostic pop

    TEST(Ed25519VerifyTests, PublishedSignaturesVerify)
    {
        for (const signed_message &each : RFC_8032)
        {
            CHECK_TRUE_TEXT(Verifies(hex(each.public_key_), hex(each.message_), hex(each.signature_)), each.name_);
        }
    }

    TEST(Ed25519VerifyTests, AFlippedBitAnywhereIsRefused)
    {
        hex signature(RFC_8032[3].signature_);
        hex public_key(RFC_8032[3].public_key_);
        hex message(RFC_8032[3].message_);

        for (hex *flipped : {&signature, &public_key, &message})
        {
            for (size_t bit = 0; bit < 8 * flipped->length(); bit++)
            {
                (*flipped)[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
                CHECK_FALSE(Verifies(public_key, message, signature));
                (*flipped)[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
            }
        }

        CHECK_FALSE(Verifies(public_key, byte_view(message).first(message.length() - 1), signature));
        CHECK_TRUE(Verifies(public_key, message, signature));
    }

    //  S plus the group order satisfies the same equation.

    TEST(Ed25519VerifyTests, AScalarThatIsNotReducedIsRefused)
    {
        const hex order("edd3f55c1a631258d69cf7a2def9de1400000000000000000000000000000010");

        for (const signed_message &each : RFC_8032)
        {
            hex signature(each.signature_);
            uint32_t carry = 0;

            for (size_t i = 0; i < 32; i++)
            {
                carry += static_cast<uint32_t>(signature[32 + i]) + order.data()[i];
                signature[32 + i] = static_cast<uint8_t>(carry);
                carry >>= 8;
            }

            CHECK_FALSE_TEXT(Verifies(hex(each.public_key_), hex(each.message_), signature), each.name_);
        }
    }

    //  Every encoding of a point of small order: anyone can sign for one.  The forgery is R = the neutral point and S = 0,
    //      which satisfies the equation for some messages with any of them.

    TEST(Ed25519VerifyTests, KeysOfSmallOrderAreRefused)
    {
        const hex forgery("01000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");

        for (const char *public_key : {"0000000000000000000000000000000000000000000000000000000000000000",
                                       "0000000000000000000000000000000000000000000000000000000000000080",
                                       "0100000000000000000000000000000000000000000000000000000000000000",
                                       "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                                       "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05",
                                       "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc85",
                                       "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a",
                                       "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac03fa"})
        {
            for (uint8_t message = 0; message < 16; message++)
            {
                CHECK_FALSE_TEXT(Verifies(hex(public_key), byte_view(&message, 1), forgery), public_key);
            }
        }
    }

    //  p, p + 1 (which is 1 again), y = 1 with the sign of an x that is 0, and a y with no x on the curve.

    TEST(Ed25519VerifyTests, KeysThatEncodeNoPointAreRefused)
    {
        for (const char *public_key : {"edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                                       "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                                       "0100000000000000000000000000000000000000000000000000000000000080",
                                       "0200000000000000000000000000000000000000000000000000000000000000"})
        {
            CHECK_FALSE_TEXT(Verifies(hex(public_key), byte_view(), hex(RFC_8032[0].signature_)), public_key);
        }
    }

    //  Implementations may differ over keys of mixed order, except where Wycheproof calls the signature invalid.

    TEST(Ed25519VerifyTests, WycheproofSignaturesVerifyOrAreRefused)
    {
        for (const wycheproof_ed25519 &test : WYCHEPROOF_ED25519)
        {
            if (hex(test.signature_).length() != ed25519_signature::SIZE)
            {
                CHECK_FALSE_TEXT(test.valid_, test.comment_);
                CHECK_FALSE_TEXT(ed25519_signature::from_bytes(hex(test.signature_)).has_value(), test.comment_);
            }
            else if (test.valid_ || !HasFlag(test.flags_, "MixedOrderPublicKey"))
            {
                CHECK_EQUAL_TEXT(test.valid_, Verifies(hex(test.key_), hex(test.message_), hex(test.signature_)), test.comment_);
            }
        }
    }

    TEST(Ed25519SignTests, PublishedKeysAndSignaturesMatch)
    {
        for (const signed_message &each : RFC_8032)
        {
            const ed25519_key_pair pair = ed25519_key_pair::from_seed(from_hex<ed25519_seed>(each.seed_));

            CHECK_BYTES(each.public_key_, pair.public_key());
            CHECK_BYTES(each.signature_, pair.sign(hex(each.message_)).value());
        }
    }

    TEST(Ed25519SignTests, AnotherKeyOrMessageGivesAnotherSignature)
    {
        const uint8_t message[] = {1, 2, 3};
        const ed25519_key_pair first = ed25519_key_pair::from_seed(from_hex<ed25519_seed>(RFC_8032[0].seed_));
        const ed25519_key_pair second = ed25519_key_pair::from_seed(from_hex<ed25519_seed>(RFC_8032[1].seed_));
        const ed25519_signature signature = first.sign(message).value();

        CHECK_TRUE(signature == first.sign(message).value());
        CHECK_FALSE(signature == second.sign(message).value());
        CHECK_FALSE(signature == first.sign(byte_view(message).first(2)).value());
        CHECK_FALSE(verify(second.public_key(), message, signature));
    }
} // namespace
