// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The header that makes an image signed, and its check.  The header sits at an offset fixed for each type of image, as a
//      hypervisor and a kernel both start with code.  The signature covers the type and the SHA-512 of the whole image,
//      header included, except for the signature's own bytes.  crypto/tools/signing_tool.py writes it.
//
//  The offsets are for assembly and that tool: little-endian fields.

#define SIGNED_IMAGE_MAGIC 0x474D4953 //  "SIMG"
#define SIGNED_IMAGE_HEADER_VERSION 1

#define SIGNED_IMAGE_HDR_MAGIC 0x00
#define SIGNED_IMAGE_HDR_HEADER_VERSION 0x04 //  16 bits
#define SIGNED_IMAGE_HDR_TYPE 0x06           //  8 bits
#define SIGNED_IMAGE_HDR_KEY_ID 0x07         //  8 bits
#define SIGNED_IMAGE_HDR_IMAGE_VERSION 0x08  //  32 bits
#define SIGNED_IMAGE_HDR_LENGTH 0x10         //  64 bits: the whole image, from its first byte
#define SIGNED_IMAGE_HDR_RESERVED 0x18
#define SIGNED_IMAGE_HDR_SIGNATURE 0x40
#define SIGNED_IMAGE_HEADER_SIZE 0x80

#define SIGNED_IMAGE_TYPE_HYPERVISOR 1
#define SIGNED_IMAGE_TYPE_KERNEL 2
#define SIGNED_IMAGE_TYPE_PROGRAM 3

#define SIGNING_PUBLIC_KEY_SIZE 32 //  Ed25519

#ifndef __ASSEMBLER__

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    typedef enum SignedImageResult
    {
        SIGNED_IMAGE_SUCCESS = 0,
        SIGNED_IMAGE_NO_HEADER,
        SIGNED_IMAGE_WRONG_TYPE,
        SIGNED_IMAGE_BAD_LENGTH,
        SIGNED_IMAGE_TOO_OLD,
        SIGNED_IMAGE_UNKNOWN_KEY,
        SIGNED_IMAGE_BAD_SIGNATURE
    } SignedImageResult;

    typedef struct SigningKey
    {
        uint8_t key_id;
        uint8_t public_key[SIGNING_PUBLIC_KEY_SIZE];
    } SigningKey;

    //  What a verifier accepts.  'minimum_version' retires images known to be bad: a signature doesn't expire.

    typedef struct SignedImagePolicy
    {
        uint32_t type;
        uint32_t header_offset;
        uint32_t minimum_version;
        uint32_t key_count;
        const SigningKey *keys;
    } SignedImagePolicy;

    typedef struct SignedImageInfo
    {
        uint64_t length;
        uint32_t image_version;
    } SignedImageInfo;

    //  'available' bytes are there to read.  The image may be shorter: only the first info->length bytes are signed, so
    //      nothing after them may be used.  The image is read more than once, so it must already be where nothing
    //      untrusted can write it.  '*info' is set only on success.

    SignedImageResult SignedImageVerify(const uint8_t *image, uint64_t available, const SignedImagePolicy *policy,
                                        SignedImageInfo *info);

    const char *SignedImageResultName(SignedImageResult result);

#ifdef __cplusplus
}
#endif

#endif
