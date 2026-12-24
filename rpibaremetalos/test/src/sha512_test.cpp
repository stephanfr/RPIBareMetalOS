// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "sha512.h"

#include <string.h>

namespace
{
    constexpr char HEX_DIGITS[] = "0123456789abcdef";

    struct DigestText
    {
        char text_[(2 * SHA512_DIGEST_SIZE) + 1];
    };

    //  Hashes 'text' 'repeats' times over, handing it to Sha512Update 'piece' bytes at a time.

    DigestText HashOf(const char *text, size_t repeats = 1, size_t piece = 1000)
    {
        const size_t length = strnlen(text, 1000);
        uint8_t digest[SHA512_DIGEST_SIZE];
        DigestText result = {};
        Sha512 hash;

        Sha512Init(&hash);

        for (size_t repeat = 0; repeat < repeats; repeat++)
        {
            for (size_t at = 0; at < length; at += piece)
            {
                Sha512Update(&hash, reinterpret_cast<const uint8_t *>(text) + at, (length - at < piece) ? length - at : piece);
            }
        }

        Sha512Final(&hash, digest);

        for (size_t i = 0; i < SHA512_DIGEST_SIZE; i++)
        {
            result.text_[2 * i] = HEX_DIGITS[digest[i] >> 4];
            result.text_[(2 * i) + 1] = HEX_DIGITS[digest[i] & 0xF];
        }

        return result;
    }

    constexpr char TWO_BLOCKS[] = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
                                  "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(Sha512Tests)
    {};
#pragma GCC diagnostic pop

    //  FIPS 180-4's examples, and the empty message.

    TEST(Sha512Tests, PublishedDigestsMatch)
    {
        STRCMP_EQUAL("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e", HashOf("").text_);
        STRCMP_EQUAL("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", HashOf("abc").text_);
        STRCMP_EQUAL("8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909", HashOf(TWO_BLOCKS).text_);
        STRCMP_EQUAL("e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973ebde0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b", HashOf("aaaaaaaaaa", 100000).text_);
    }

    TEST(Sha512Tests, ThePiecesAMessageComesInDontMatter)
    {
        const DigestText whole = HashOf(TWO_BLOCKS, 20);

        for (size_t piece = 1; piece <= 112; piece++)
        {
            STRCMP_EQUAL(whole.text_, HashOf(TWO_BLOCKS, 20, piece).text_);
        }
    }

    //  The padding needs a second block once fewer than 17 bytes of the last one are free.

    TEST(Sha512Tests, EveryPaddingLengthAroundABlockIsRight)
    {
        STRCMP_EQUAL("fa9121c7b32b9e01733d034cfc78cbf67f926c7ed83e82200ef86818196921760b4beff48404df811b953828274461673c68d04e297b0eb7b2b4d60fc6b566a2", HashOf("a", 111).text_);
        STRCMP_EQUAL("c01d080efd492776a1c43bd23dd99d0a2e626d481e16782e75d54c2503b5dc32bd05f0f1ba33e568b88fd2d970929b719ecbb152f58f130a407c8830604b70ca", HashOf("a", 112).text_);
        STRCMP_EQUAL("828613968b501dc00a97e08c73b118aa8876c26b8aac93df128502ab360f91bab50a51e088769a5c1eff4782ace147dce3642554199876374291f5d921629502", HashOf("a", 127).text_);
        STRCMP_EQUAL("b73d1929aa615934e61a871596b3f3b33359f42b8175602e89f7e06e5f658a243667807ed300314b95cacdd579f3e33abdfbe351909519a846d465c59582f321", HashOf("a", 128).text_);
        STRCMP_EQUAL("4f681e0bd53cda4b5a2041cc8a06f2eabde44fb16c951fbd5b87702f07aeab611565b19c47fde30587177ebb852e3971bbd8d3fd30da18d71037dfbd98420429", HashOf("a", 129).text_);
    }
} // namespace
