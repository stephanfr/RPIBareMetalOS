// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "signed_image.h"

#include <string.h>

#include "signed_image_fixture.h" //  a hypervisor image, version 5, signed by the build with the test key
#include "signing_keys.h"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(SignedImageTests)
    {
        uint8_t image[sizeof(FIXTURE_IMAGE) + 16] = {};
        SigningKey keys[2] = {{9, {}}, SIGNING_KEYS[0]};
        SignedImagePolicy policy = {SIGNED_IMAGE_TYPE_HYPERVISOR, FIXTURE_HEADER_OFFSET, 5, 2, keys};
        SignedImageInfo info = {};

        void setup() override
        {
            memcpy(image, FIXTURE_IMAGE, sizeof(FIXTURE_IMAGE));
        }

        uint8_t &Header(uint32_t offset)
        {
            return image[FIXTURE_HEADER_OFFSET + offset];
        }

        void CheckResult(SignedImageResult expected, uint64_t available = sizeof(FIXTURE_IMAGE))
        {
            STRCMP_EQUAL(SignedImageResultName(expected), SignedImageResultName(SignedImageVerify(image, available, &policy, &info)));
        }
    };
#pragma GCC diagnostic pop

    TEST(SignedImageTests, AnImageTheToolSignedVerifies)
    {
        CheckResult(SIGNED_IMAGE_SUCCESS);
        CHECK_EQUAL(sizeof(FIXTURE_IMAGE), info.length);
        CHECK_EQUAL(5u, info.image_version);
    }

    //  What follows a signed image isn't covered: the length says where to stop.

    TEST(SignedImageTests, BytesAfterTheImageAreLeftOutOfTheReportedLength)
    {
        image[sizeof(FIXTURE_IMAGE)] = 0xAA;

        CheckResult(SIGNED_IMAGE_SUCCESS, sizeof(image));
        CHECK_EQUAL(sizeof(FIXTURE_IMAGE), info.length);
    }

    TEST(SignedImageTests, AnyChangedByteIsRefused)
    {
        for (size_t i = 0; i < sizeof(FIXTURE_IMAGE); i++)
        {
            image[i] ^= 0x10;
            CHECK_TRUE(SignedImageVerify(image, sizeof(FIXTURE_IMAGE), &policy, &info) != SIGNED_IMAGE_SUCCESS);
            image[i] ^= 0x10;
        }

        CHECK_EQUAL(0u, info.length);
        CheckResult(SIGNED_IMAGE_SUCCESS);
    }

    TEST(SignedImageTests, AnotherTypeOfImageIsRefusedEvenRelabelled)
    {
        policy.type = SIGNED_IMAGE_TYPE_KERNEL;
        CheckResult(SIGNED_IMAGE_WRONG_TYPE);

        Header(SIGNED_IMAGE_HDR_TYPE) = SIGNED_IMAGE_TYPE_KERNEL;
        CheckResult(SIGNED_IMAGE_BAD_SIGNATURE);
    }

    TEST(SignedImageTests, AVersionBelowTheMinimumIsRefusedEvenRelabelled)
    {
        policy.minimum_version = 6;
        CheckResult(SIGNED_IMAGE_TOO_OLD);

        Header(SIGNED_IMAGE_HDR_IMAGE_VERSION) = 6;
        CheckResult(SIGNED_IMAGE_BAD_SIGNATURE);
    }

    TEST(SignedImageTests, OnlyTheTrustedKeyWithTheImagesIdCounts)
    {
        keys[1].key_id = 2;
        CheckResult(SIGNED_IMAGE_UNKNOWN_KEY);

        keys[0].key_id = 1;
        CheckResult(SIGNED_IMAGE_BAD_SIGNATURE);

        policy.key_count = 0;
        CheckResult(SIGNED_IMAGE_UNKNOWN_KEY);
    }

    TEST(SignedImageTests, ALengthOutsideTheImageIsRefused)
    {
        CheckResult(SIGNED_IMAGE_BAD_LENGTH, sizeof(FIXTURE_IMAGE) - 1);

        Header(SIGNED_IMAGE_HDR_LENGTH + 7) = 0xFF;
        CheckResult(SIGNED_IMAGE_BAD_LENGTH);

        const uint32_t inside_header = FIXTURE_HEADER_OFFSET + SIGNED_IMAGE_HEADER_SIZE - 1;

        Header(SIGNED_IMAGE_HDR_LENGTH + 7) = 0;
        Header(SIGNED_IMAGE_HDR_LENGTH) = static_cast<uint8_t>(inside_header);
        Header(SIGNED_IMAGE_HDR_LENGTH + 1) = static_cast<uint8_t>(inside_header >> 8);
        CheckResult(SIGNED_IMAGE_BAD_LENGTH);
    }

    TEST(SignedImageTests, AnImageWithoutAWholeHeaderIsNotASignedImage)
    {
        CheckResult(SIGNED_IMAGE_NO_HEADER, 0);
        CheckResult(SIGNED_IMAGE_NO_HEADER, FIXTURE_HEADER_OFFSET + SIGNED_IMAGE_HEADER_SIZE - 1);

        Header(SIGNED_IMAGE_HDR_HEADER_VERSION) = SIGNED_IMAGE_HEADER_VERSION + 1;
        CheckResult(SIGNED_IMAGE_NO_HEADER);
    }

    TEST(SignedImageTests, TheDefaultBuildSaysItTrustsTheTestKey)
    {
        CHECK_EQUAL(1, SIGNING_KEYS_INCLUDE_TEST_KEY);
    }
} // namespace
