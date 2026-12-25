// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  One published answer from each algorithm, from the library as it is built for the target.

#include "minimalcrypto.h"
#include "target_support.h"

namespace
{
    using namespace minimalcrypto;

    constexpr uint8_t ABC[] = {'a', 'b', 'c'};

    template <size_t SIZE>
    void Expect(const char (&hex)[SIZE], byte_view bytes)
    {
        const auto digit = [](char c) -> uint32_t { return static_cast<uint32_t>((c <= '9') ? c - '0' : c - 'a' + 10); };

        bool same = bytes.length() == SIZE / 2;

        for (size_t i = 0; i < SIZE / 2; i++)
        {
            same = same && (bytes[i] == ((digit(hex[2 * i]) << 4) | digit(hex[(2 * i) + 1])));
        }

        if (!same)
        {
            target::write("WRONG: ");
            target::write(hex);
            target::write("\n");
            target::exit(1);
        }
    }
} // namespace

extern "C" [[noreturn]] void _start()
{
    //  RFC 8032's test 2, whose seed also serves as every other key.

    const uint8_t seed[32] = {0x4c, 0xcd, 0x08, 0x9b, 0x28, 0xff, 0x96, 0xda, 0x9d, 0xb6, 0xc3, 0x46, 0xec, 0x11, 0x4e, 0x0f,
                              0x5b, 0x8a, 0x31, 0x9f, 0x35, 0xab, 0xa6, 0x24, 0xda, 0x8c, 0xf6, 0xed, 0x4f, 0xb8, 0xa6, 0xfb};
    const uint8_t message[] = {0x72};

    Expect("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", sha256().update(ABC).finish());
    Expect("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", sha512().update(ABC).finish());

    const ed25519_key_pair pair = ed25519_key_pair::from_seed(ed25519_seed(seed));
    const ed25519_key_pair::sign_result signature = pair.sign(message);

    Expect("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", pair.public_key());

    if (!signature.has_value() || !verify(pair.public_key(), message, *signature) || verify(pair.public_key(), ABC, *signature))
    {
        target::write("WRONG: signing\n");
        target::exit(1);
    }

    Expect("92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00", *signature);

    //  RFC 7748's base point times 9, and RFC 8439's block and tag.

    uint8_t nine[32] = {9};
    Expect("422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079", x25519_private_key(x25519_scalar(nine)).public_key());

    uint8_t key[32];
    uint8_t block[16] = {};

    for (uint8_t i = 0; i < 32; i++)
    {
        key[i] = i;
    }

    chacha20(chacha20_key(key), chacha20_nonce({0, 0, 0, 9, 0, 0, 0, 0x4a, 0, 0, 0, 0}), 1).apply(byte_region(block));
    Expect("10f1e7e4d13b5915500fdd1fa32071c4", block);

    uint8_t two[32] = {2};
    uint8_t ones[16];

    for (uint8_t &byte : ones)
    {
        byte = 0xff;
    }

    Expect("03000000000000000000000000000000", poly1305(poly1305_key(two)).update(ones).finish());

    target::write("OK (known answers on AArch64)\n");
    target::exit(0);
}
