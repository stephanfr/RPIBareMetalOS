// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  SHA-512 (FIPS 180-4), in pieces of any size:
//
//      Sha512 hash;
//      Sha512Init(&hash);
//      Sha512Update(&hash, image, size);
//      Sha512Final(&hash, digest);

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define SHA512_DIGEST_SIZE 64
#define SHA512_BLOCK_SIZE 128

    typedef struct Sha512
    {
        uint64_t state[8];
        uint64_t length; //  bytes hashed so far
        uint8_t block[SHA512_BLOCK_SIZE];
    } Sha512;

    void Sha512Init(Sha512 *hash);
    void Sha512Update(Sha512 *hash, const uint8_t *data, size_t size);

    //  Leaves 'hash' spent: it needs Sha512Init before it is used again.

    void Sha512Final(Sha512 *hash, uint8_t digest[SHA512_DIGEST_SIZE]);

#ifdef __cplusplus
}
#endif
