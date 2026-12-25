// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "sha2.h"

namespace
{
    using namespace minimalcrypto;

    byte_view Text(const char *text)
    {
        size_t length = 0;

        while (text[length] != 0)
        {
            length++;
        }

        return byte_view(reinterpret_cast<const uint8_t *>(text), length);
    }

    //  'count' letter a's, in pieces of 'piece'.

    template <typename HASH>
    typename HASH::digest_type HashOfAs(size_t count, size_t piece = 1000)
    {
        uint8_t as[1000];

        for (uint8_t &a : as)
        {
            a = 'a';
        }

        HASH hash;

        for (; count > 0; count -= minstd::min(count, piece))
        {
            hash.update(byte_view(as).first(minstd::min(count, piece)));
        }

        return hash.finish();
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(Sha256Tests)
    {};

    TEST_GROUP(Sha512Tests)
    {};
#pragma GCC diagnostic pop

    //  FIPS 180-4's examples, and the empty message.

    TEST(Sha256Tests, PublishedDigestsMatch)
    {
        CHECK_BYTES("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", sha256().finish());
        CHECK_BYTES("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", sha256().update(Text("abc")).finish());
        CHECK_BYTES("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                    sha256().update(Text("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")).finish());
        CHECK_BYTES("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", HashOfAs<sha256>(1000000));
    }

    TEST(Sha512Tests, PublishedDigestsMatch)
    {
        CHECK_BYTES("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e", sha512().finish());
        CHECK_BYTES("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", sha512().update(Text("abc")).finish());
        CHECK_BYTES("8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909",
                    sha512().update(Text("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu")).finish());
        CHECK_BYTES("e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973ebde0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b", HashOfAs<sha512>(1000000));
    }

    //  The padding needs another block once too little of the last one is free.

    TEST(Sha256Tests, EveryPaddingLengthAroundABlockIsRight)
    {
        CHECK_BYTES("9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318", HashOfAs<sha256>(55));
        CHECK_BYTES("b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a", HashOfAs<sha256>(56));
        CHECK_BYTES("7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34", HashOfAs<sha256>(63));
        CHECK_BYTES("ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb", HashOfAs<sha256>(64));
        CHECK_BYTES("635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0", HashOfAs<sha256>(65));
    }

    TEST(Sha512Tests, EveryPaddingLengthAroundABlockIsRight)
    {
        CHECK_BYTES("fa9121c7b32b9e01733d034cfc78cbf67f926c7ed83e82200ef86818196921760b4beff48404df811b953828274461673c68d04e297b0eb7b2b4d60fc6b566a2", HashOfAs<sha512>(111));
        CHECK_BYTES("c01d080efd492776a1c43bd23dd99d0a2e626d481e16782e75d54c2503b5dc32bd05f0f1ba33e568b88fd2d970929b719ecbb152f58f130a407c8830604b70ca", HashOfAs<sha512>(112));
        CHECK_BYTES("828613968b501dc00a97e08c73b118aa8876c26b8aac93df128502ab360f91bab50a51e088769a5c1eff4782ace147dce3642554199876374291f5d921629502", HashOfAs<sha512>(127));
        CHECK_BYTES("b73d1929aa615934e61a871596b3f3b33359f42b8175602e89f7e06e5f658a243667807ed300314b95cacdd579f3e33abdfbe351909519a846d465c59582f321", HashOfAs<sha512>(128));
        CHECK_BYTES("4f681e0bd53cda4b5a2041cc8a06f2eabde44fb16c951fbd5b87702f07aeab611565b19c47fde30587177ebb852e3971bbd8d3fd30da18d71037dfbd98420429", HashOfAs<sha512>(129));
    }

    TEST(Sha256Tests, ThePiecesAMessageComesInDontMatter)
    {
        const sha256::digest_type whole = HashOfAs<sha256>(500);

        for (size_t piece = 1; piece <= 200; piece++)
        {
            CHECK_TRUE(whole == HashOfAs<sha256>(500, piece));
        }
    }

    TEST(Sha512Tests, ThePiecesAMessageComesInDontMatter)
    {
        const sha512::digest_type whole = HashOfAs<sha512>(500);

        for (size_t piece = 1; piece <= 300; piece++)
        {
            CHECK_TRUE(whole == HashOfAs<sha512>(500, piece));
        }
    }

    TEST(Sha512Tests, AFinishedHashStartsAfresh)
    {
        sha512 hash;

        (void)hash.update(Text("something else")).finish();
        CHECK_TRUE(hash.update(Text("abc")).finish() == sha512().update(Text("abc")).finish());

        const sha512::secret_digest_type secret = hash.update(Text("abc")).finish_secret();
        CHECK_BYTES("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", secret.expose());
        CHECK_TRUE(hash.finish() == sha512().finish());
    }
} // namespace
