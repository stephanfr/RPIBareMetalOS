// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "chacha20.h"
#include "poly1305.h"

#include "../vectors/wycheproof_chacha20_poly1305.h"

namespace
{
    using namespace minimalcrypto;

    constexpr char COUNTING_KEY[] = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

    //  RFC 8439, section 2.4.2.

    constexpr char SUNSCREEN[] = "4c616469657320616e642047656e746c656d656e206f662074686520636c617373206f66202739393a204966204920636f756c64206f6666657220796f75"
                                 "206f6e6c79206f6e652074697020666f7220746865206675747572652c2073756e73637265656e20776f756c642062652069742e";
    constexpr char SUNSCREEN_CIPHERTEXT[] = "6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dabcd62b3571639d624e65152ab8f530c359f0861d8"
                                            "07ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf806818ce91ab77937365af90bbf74a35be6b40b8eedf2785e42874d";

    //  RFC 8439's combination of the two, section 2.8.  It isn't in the library: SSH combines them another way.

    poly1305_tag TagOf(const chacha20_key &key, const chacha20_nonce &nonce, byte_view extra, byte_view ciphertext)
    {
        const uint8_t zeros[16] = {};
        uint8_t lengths[16];

        for (size_t i = 0; i < 8; i++)
        {
            lengths[i] = static_cast<uint8_t>(static_cast<uint64_t>(extra.length()) >> (8 * i));
            lengths[8 + i] = static_cast<uint8_t>(static_cast<uint64_t>(ciphertext.length()) >> (8 * i));
        }

        return poly1305(chacha20(key, nonce).next<poly1305_key>())
                .update(extra)
                .update(byte_view(zeros).first((16 - (extra.length() % 16)) % 16))
                .update(ciphertext)
                .update(byte_view(zeros).first((16 - (ciphertext.length() % 16)) % 16))
                .update(lengths)
                .finish();
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChaCha20Tests)
    {};

    TEST_GROUP(Poly1305Tests)
    {};
#pragma GCC diagnostic pop

    TEST(ChaCha20Tests, PublishedKeyStreamAndMessageMatch)
    {
        const chacha20_key key = from_hex<chacha20_key>(COUNTING_KEY);
        hex block("00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");

        chacha20(key, from_hex<chacha20_nonce>("000000090000004a00000000"), 1).apply(block.region());
        CHECK_BYTES("10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4ed2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e", block);

        hex message(SUNSCREEN);

        chacha20(key, from_hex<chacha20_nonce>("000000000000004a00000000"), 1).apply(message.region());
        CHECK_BYTES(SUNSCREEN_CIPHERTEXT, message);
    }

    TEST(ChaCha20Tests, ThePiecesAMessageComesInDontMatter)
    {
        const chacha20_key key = from_hex<chacha20_key>(COUNTING_KEY);
        const chacha20_nonce nonce = from_hex<chacha20_nonce>("000000000000004a00000000");

        for (size_t piece = 1; piece <= 114; piece++)
        {
            hex message(SUNSCREEN);
            chacha20 cipher(key, nonce, 1);

            for (size_t at = 0; at < message.length(); at += piece)
            {
                cipher.apply(message.region().subregion(at, piece));
            }

            CHECK_BYTES(SUNSCREEN_CIPHERTEXT, message);
        }
    }

    //  RFC 8439, section 2.5.2, and the cases of appendix A.3 that end just past 2^130 - 5 or carry all the way.

    TEST(Poly1305Tests, PublishedTagsMatch)
    {
        struct authenticated
        {
            const char *key_;
            const char *message_;
            const char *tag_;
        };

        const authenticated published[] = {
            {"85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b", "43727970746f6772617068696320466f72756d2052657365617263682047726f7570", "a8061dc1305136c6c22b8baf0c0127a9"},
            {"0200000000000000000000000000000000000000000000000000000000000000", "ffffffffffffffffffffffffffffffff", "03000000000000000000000000000000"},
            {"02000000000000000000000000000000ffffffffffffffffffffffffffffffff", "02000000000000000000000000000000", "03000000000000000000000000000000"},
            {"0100000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffff0ffffffffffffffffffffffffffffff11000000000000000000000000000000", "05000000000000000000000000000000"},
            {"0100000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffffbfefefefefefefefefefefefefefefe01010101010101010101010101010101", "00000000000000000000000000000000"},
            {"0200000000000000000000000000000000000000000000000000000000000000", "fdffffffffffffffffffffffffffffff", "faffffffffffffffffffffffffffffff"},
        };

        for (const authenticated &each : published)
        {
            CHECK_BYTES(each.tag_, poly1305(from_hex<poly1305_key>(each.key_)).update(hex(each.message_)).finish());
        }
    }

    TEST(Poly1305Tests, ThePiecesAMessageComesInDontMatter)
    {
        const poly1305_key key = from_hex<poly1305_key>("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b");
        const hex message(SUNSCREEN);
        const poly1305_tag whole = poly1305(key).update(message).finish();

        for (size_t piece = 1; piece <= 114; piece++)
        {
            poly1305 authenticator(key);

            for (size_t at = 0; at < message.length(); at += piece)
            {
                authenticator.update(byte_view(message).subview(at, piece));
            }

            CHECK_TRUE(whole == authenticator.finish());
        }
    }

    TEST(Poly1305Tests, WycheproofMessagesDecryptOrAreRefused)
    {
        size_t accepted = 0;

        for (const wycheproof_chacha20_poly1305 &test : WYCHEPROOF_CHACHA20_POLY1305)
        {
            const chacha20_key key = from_hex<chacha20_key>(test.key_);
            const chacha20_nonce nonce = from_hex<chacha20_nonce>(test.nonce_);
            hex bytes(test.ciphertext_);
            const bool matches = TagOf(key, nonce, hex(test.extra_), bytes) == from_hex<poly1305_tag>(test.tag_);

            CHECK_EQUAL_TEXT(test.valid_, matches, test.comment_);

            if (matches)
            {
                chacha20(key, nonce, 1).apply(bytes.region());
                CHECK_BYTES(test.message_, bytes);
                accepted++;
            }
        }

        CHECK_TRUE(accepted > 200);
    }
} // namespace
