// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "chacha20.h"
#include "random_generator.h"

namespace
{
    using namespace minimalcrypto;

    constexpr char SEED[] = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
    constexpr char OTHER_SEED[] = "ff0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

    using number = public_bytes<16, struct number_purpose>;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(RandomGeneratorTests)
    {};
#pragma GCC diagnostic pop

    TEST(RandomGeneratorTests, TheSeedDecidesTheNumbers)
    {
        random_generator first(from_hex<random_seed>(SEED));
        random_generator same(from_hex<random_seed>(SEED));
        random_generator other(from_hex<random_seed>(OTHER_SEED));

        for (uint32_t i = 0; i < 100; i++)
        {
            const number value = first.next<number>();

            CHECK_TRUE(value == same.next<number>());
            CHECK_FALSE(value == other.next<number>());
        }
    }

    //  The first pool is what the seed's own key stream holds after the next key.

    TEST(RandomGeneratorTests, ThePoolFollowsTheNextKeyInTheKeyStream)
    {
        uint8_t stream[32 + 256] = {};
        uint8_t numbers[256 + 32];

        chacha20(from_hex<chacha20_key>(SEED), chacha20_nonce({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})).apply(byte_region(stream));
        random_generator(from_hex<random_seed>(SEED)).fill(byte_region(numbers));

        MEMCMP_EQUAL(stream + 32, numbers, 256);

        uint8_t next_stream[64] = {};
        const chacha20_key next_key = chacha20_key::from_bytes(byte_view(stream).first(32)).value();

        chacha20(next_key, chacha20_nonce({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})).apply(byte_region(next_stream));
        MEMCMP_EQUAL(next_stream + 32, numbers + 256, 32);
    }

    TEST(RandomGeneratorTests, ThePiecesNumbersAreTakenInDontMatter)
    {
        uint8_t whole[1000];

        random_generator(from_hex<random_seed>(SEED)).fill(byte_region(whole));

        for (const size_t piece : {1, 7, 255, 256, 257, 999})
        {
            random_generator random(from_hex<random_seed>(SEED));
            uint8_t pieces[1000];

            for (size_t at = 0; at < sizeof(pieces); at += piece)
            {
                random.fill(byte_region(pieces).subregion(at, piece));
            }

            MEMCMP_EQUAL(whole, pieces, sizeof(whole));
        }
    }

    TEST(RandomGeneratorTests, NumbersAlreadyGivenAreNotInMemory)
    {
        random_generator random(from_hex<random_seed>(SEED));

        (void)random.next<number>();

        const number given = random.next<number>();
        const byte_view memory(reinterpret_cast<const uint8_t *>(&random), sizeof(random));

        for (size_t at = 0; at + number::SIZE <= memory.length(); at++)
        {
            CHECK_FALSE(number::from_bytes(memory.subview(at, number::SIZE)).value() == given);
        }
    }

    TEST(RandomGeneratorTests, ReseedingDependsOnWhatCameBeforeToo)
    {
        random_generator first(from_hex<random_seed>(SEED));
        random_generator second(from_hex<random_seed>(OTHER_SEED));
        random_generator plain(from_hex<random_seed>(SEED));

        first.reseed(from_hex<random_seed>(OTHER_SEED));
        second.reseed(from_hex<random_seed>(OTHER_SEED));

        const number reseeded = first.next<number>();

        CHECK_FALSE(reseeded == second.next<number>());
        CHECK_FALSE(reseeded == plain.next<number>());
    }

    TEST(RandomGeneratorTests, EveryBitIsSetAboutHalfTheTime)
    {
        random_generator random(from_hex<random_seed>(SEED));
        uint32_t set[128] = {};

        for (uint32_t i = 0; i < 10000; i++)
        {
            const number value = random.next<number>();

            for (size_t bit = 0; bit < 128; bit++)
            {
                set[bit] += (value.view()[bit / 8] >> (bit % 8)) & 1u;
            }
        }

        //  Six standard deviations, of 50 each.

        for (const uint32_t count : set)
        {
            CHECK_TRUE((count > 4700) && (count < 5300));
        }
    }
} // namespace
