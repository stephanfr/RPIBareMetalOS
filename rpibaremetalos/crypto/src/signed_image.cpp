// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "signed_image.h"

#include <bytes.h>
#include <ed25519.h>
#include <sha2.h>

namespace
{
    using minimalcrypto::byte_view;
    using minimalcrypto::ed25519_public_key;
    using minimalcrypto::ed25519_signature;
    using minimalcrypto::sha512;

    static_assert(SIGNING_PUBLIC_KEY_SIZE == ed25519_public_key::SIZE);
    static_assert(SIGNED_IMAGE_HEADER_SIZE - SIGNED_IMAGE_HDR_SIGNATURE == ed25519_signature::SIZE);

    //  The signed message: what this is, so the key's signature on anything else never passes for one, the image's type,
    //      and its digest.

    constexpr char MESSAGE_TAG[] = "RPIBMOS-image-v1";
    constexpr size_t MESSAGE_TAG_SIZE = sizeof(MESSAGE_TAG) - 1;

    using message_type = minstd::array<uint8_t, MESSAGE_TAG_SIZE + 1 + sha512::DIGEST_SIZE>;

    //  Out of line, so the hash isn't on the stack during the signature check: EL2 and EL3 have 4 KB of it.

    [[gnu::noinline]] void BuildMessage(uint8_t type, byte_view before_signature, byte_view after_signature, message_type &message)
    {
        const sha512::digest_type digest = sha512().update(before_signature).update(after_signature).finish();

        for (size_t i = 0; i < MESSAGE_TAG_SIZE; i++)
        {
            message[i] = static_cast<uint8_t>(MESSAGE_TAG[i]);
        }

        message[MESSAGE_TAG_SIZE] = type;
        minimalcrypto::byte_region(message).subregion(MESSAGE_TAG_SIZE + 1).put(digest);
    }
} // namespace

SignedImageResult SignedImageVerify(const uint8_t *image, uint64_t available, const SignedImagePolicy *policy,
                                    SignedImageInfo *info)
{
    const uint64_t header_end = static_cast<uint64_t>(policy->header_offset) + SIGNED_IMAGE_HEADER_SIZE;

    if (available < header_end)
    {
        return SIGNED_IMAGE_NO_HEADER;
    }

    const byte_view header = byte_view(image, available).subview(policy->header_offset, SIGNED_IMAGE_HEADER_SIZE);
    const uint32_t header_version = header[SIGNED_IMAGE_HDR_HEADER_VERSION] | (header[SIGNED_IMAGE_HDR_HEADER_VERSION + 1] << 8);

    if ((header.le32(SIGNED_IMAGE_HDR_MAGIC) != SIGNED_IMAGE_MAGIC) || (header_version != SIGNED_IMAGE_HEADER_VERSION))
    {
        return SIGNED_IMAGE_NO_HEADER;
    }

    const uint8_t type = header[SIGNED_IMAGE_HDR_TYPE];
    const uint8_t key_id = header[SIGNED_IMAGE_HDR_KEY_ID];
    const uint32_t image_version = header.le32(SIGNED_IMAGE_HDR_IMAGE_VERSION);
    const uint64_t length = header.le64(SIGNED_IMAGE_HDR_LENGTH);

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

    uint32_t key = 0;

    while ((key < policy->key_count) && (policy->keys[key].key_id != key_id))
    {
        key++;
    }

    if (key == policy->key_count)
    {
        return SIGNED_IMAGE_UNKNOWN_KEY;
    }

    const byte_view signed_image(image, length);
    message_type message;

    BuildMessage(type, signed_image.first(policy->header_offset + SIGNED_IMAGE_HDR_SIGNATURE), signed_image.subview(header_end), message);

    const ed25519_signature::bytes_result signature = ed25519_signature::from_bytes(header.subview(SIGNED_IMAGE_HDR_SIGNATURE));

    if (!signature.has_value() || !minimalcrypto::verify(ed25519_public_key(policy->keys[key].public_key), message, *signature))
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
