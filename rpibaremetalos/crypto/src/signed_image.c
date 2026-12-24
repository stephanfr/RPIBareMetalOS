// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "signed_image.h"

#include "sha512.h"

//  The signed message: what this is, so the key's signature on anything else never passes for one, the image's type, and
//      its digest.

#define MESSAGE_TAG_SIZE 16
#define MESSAGE_SIZE (MESSAGE_TAG_SIZE + 1 + SHA512_DIGEST_SIZE)

static const char MESSAGE_TAG[MESSAGE_TAG_SIZE + 1] = "RPIBMOS-image-v1";

//  Byte reads, as an image may be at any address and the builds forbid unaligned accesses.

static uint64_t ReadLittleEndian(const uint8_t *bytes, uint32_t size)
{
    uint64_t value = 0;

    for (uint32_t i = size; i > 0; i--)
    {
        value = (value << 8) | bytes[i - 1];
    }

    return value;
}

SignedImageResult SignedImageVerify(const uint8_t *image, uint64_t available, const SignedImagePolicy *policy,
                                    SignedImageInfo *info)
{
    const uint64_t header_end = (uint64_t)policy->header_offset + SIGNED_IMAGE_HEADER_SIZE;

    if (available < header_end)
    {
        return SIGNED_IMAGE_NO_HEADER;
    }

    const uint8_t *header = image + policy->header_offset;

    if ((ReadLittleEndian(header + SIGNED_IMAGE_HDR_MAGIC, 4) != SIGNED_IMAGE_MAGIC) ||
        (ReadLittleEndian(header + SIGNED_IMAGE_HDR_HEADER_VERSION, 2) != SIGNED_IMAGE_HEADER_VERSION))
    {
        return SIGNED_IMAGE_NO_HEADER;
    }

    const uint8_t type = header[SIGNED_IMAGE_HDR_TYPE];
    const uint8_t key_id = header[SIGNED_IMAGE_HDR_KEY_ID];
    const uint32_t image_version = (uint32_t)ReadLittleEndian(header + SIGNED_IMAGE_HDR_IMAGE_VERSION, 4);
    const uint64_t length = ReadLittleEndian(header + SIGNED_IMAGE_HDR_LENGTH, 8);

    if (type != policy->type)
    {
        return SIGNED_IMAGE_WRONG_TYPE;
    }

    if ((length < header_end) || (length > available))
    {
        return SIGNED_IMAGE_BAD_LENGTH;
    }

    if (image_version < policy->minimum_version)
    {
        return SIGNED_IMAGE_TOO_OLD;
    }

    const SigningKey *key = 0;

    for (uint32_t i = 0; i < policy->key_count; i++)
    {
        if (policy->keys[i].key_id == key_id)
        {
            key = &policy->keys[i];
            break;
        }
    }

    if (key == 0)
    {
        return SIGNED_IMAGE_UNKNOWN_KEY;
    }

    uint8_t message[MESSAGE_SIZE];

    for (uint32_t i = 0; i < MESSAGE_TAG_SIZE; i++)
    {
        message[i] = (uint8_t)MESSAGE_TAG[i];
    }

    message[MESSAGE_TAG_SIZE] = type;

    {
        Sha512 hash;

        Sha512Init(&hash);
        Sha512Update(&hash, image, (uint64_t)policy->header_offset + SIGNED_IMAGE_HDR_SIGNATURE);
        Sha512Update(&hash, image + header_end, length - header_end);
        Sha512Final(&hash, message + MESSAGE_TAG_SIZE + 1);
    }

    if (!Ed25519Verify(header + SIGNED_IMAGE_HDR_SIGNATURE, key->public_key, message, MESSAGE_SIZE))
    {
        return SIGNED_IMAGE_BAD_SIGNATURE;
    }

    info->length = length;
    info->image_version = image_version;

    return SIGNED_IMAGE_SUCCESS;
}

const char *SignedImageResultName(SignedImageResult result)
{
    switch (result)
    {
    case SIGNED_IMAGE_SUCCESS:
        return "signature valid";
    case SIGNED_IMAGE_NO_HEADER:
        return "not a signed image";
    case SIGNED_IMAGE_WRONG_TYPE:
        return "signed as another type of image";
    case SIGNED_IMAGE_BAD_LENGTH:
        return "length out of range";
    case SIGNED_IMAGE_TOO_OLD:
        return "version below the minimum";
    case SIGNED_IMAGE_UNKNOWN_KEY:
        return "signed with an unknown key";
    case SIGNED_IMAGE_BAD_SIGNATURE:
        return "signature doesn't match";
    }

    return "unknown result";
}
