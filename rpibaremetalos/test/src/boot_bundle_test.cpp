// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/boot_bundle.h"

#include <stddef.h>
#include <string.h>

#include "boot_bundle_config.h"
#include "hypervisor_config.h"
#include "signed_image.h"
#include "uapi/program_record.h"

namespace
{
    using minstd::byte_view;
    using minstd::string_view;

    constexpr size_t PAGE = BOOT_BUNDLE_ALIGNMENT;

    //  A hypervisor on pages 0-1, "console" on 2-3, "sd-card" on 4-6, and zeros after.

    constexpr size_t HYPERVISOR_LENGTH = PAGE + 1;
    constexpr size_t CONSOLE_AT = 2 * PAGE;
    constexpr size_t CONSOLE_LENGTH = 2 * PAGE;
    constexpr size_t SD_CARD_AT = 4 * PAGE;
    constexpr size_t SD_CARD_LENGTH = 2 * PAGE + 100;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(BootBundleTests)
    {
        uint8_t bundle[8 * PAGE] = {};

        void setup() override
        {
            PutHeader(HYPERVISOR_HDR_SIGNED, SIGNED_IMAGE_TYPE_HYPERVISOR, HYPERVISOR_LENGTH);
            PutDriver(CONSOLE_AT, "console", CONSOLE_LENGTH);
            PutDriver(SD_CARD_AT, "sd-card", SD_CARD_LENGTH);
        }

        void PutHeader(size_t at, uint8_t type, uint64_t length)
        {
            const uint32_t magic = SIGNED_IMAGE_MAGIC;

            memcpy(bundle + at + SIGNED_IMAGE_HDR_MAGIC, &magic, sizeof(magic));
            bundle[at + SIGNED_IMAGE_HDR_TYPE] = type;
            memcpy(bundle + at + SIGNED_IMAGE_HDR_LENGTH, &length, sizeof(length));
        }

        void PutDriver(size_t at, string_view name, uint64_t length)
        {
            PutHeader(at, SIGNED_IMAGE_TYPE_PROGRAM, length);
            memcpy(bundle + at + PROGRAM_FILE_RECORD_OFFSET + offsetof(ProgramRecord, name_), name.data(), name.length());
        }

        void CheckFound(string_view name, size_t at, size_t length)
        {
            const auto file = FindInBootBundle(byte_view(bundle), name);

            CHECK_TRUE(file.has_value());
            POINTERS_EQUAL(bundle + at, file->data());
            CHECK_EQUAL(length, file->length());
        }

        bool Finds(string_view name, size_t length = sizeof(bundle))
        {
            return FindInBootBundle(byte_view(bundle, length), name).has_value();
        }
    };
#pragma GCC diagnostic pop

    TEST(BootBundleTests, FindsEachDriverByItsName)
    {
        CheckFound("console", CONSOLE_AT, CONSOLE_LENGTH);
        CheckFound("sd-card", SD_CARD_AT, SD_CARD_LENGTH);
    }

    TEST(BootBundleTests, ANameMustMatchWhole)
    {
        const string_view names[] = {"usb", "sd-car", "sd-cards", "", "a name as long as a record's field"};

        for (const string_view name : names)
        {
            CHECK_FALSE(Finds(name));
        }
    }

    TEST(BootBundleTests, TheFirstOfTwoFilesForADriverIsTaken)
    {
        PutDriver(SD_CARD_AT, "console", SD_CARD_LENGTH);

        CheckFound("console", CONSOLE_AT, CONSOLE_LENGTH);
    }

    TEST(BootBundleTests, NothingIsFoundWithoutAHypervisorFirst)
    {
        PutHeader(HYPERVISOR_HDR_SIGNED, SIGNED_IMAGE_TYPE_PROGRAM, HYPERVISOR_LENGTH);
        CHECK_FALSE(Finds("console"));

        memset(bundle, 0, PAGE);
        CHECK_FALSE(Finds("console"));
    }

    TEST(BootBundleTests, TheWalkEndsAtTheFirstThingThatIsNotADriver)
    {
        PutHeader(CONSOLE_AT, SIGNED_IMAGE_TYPE_KERNEL, CONSOLE_LENGTH);

        CHECK_FALSE(Finds("console"));
        CHECK_FALSE(Finds("sd-card"));
    }

    TEST(BootBundleTests, ALengthOutsideTheBundleIsNotFollowed)
    {
        const uint64_t lengths[] = {0, SIGNED_IMAGE_HEADER_SIZE - 1, sizeof(bundle) - CONSOLE_AT + 1, ~uint64_t{0}};

        for (const uint64_t length : lengths)
        {
            PutHeader(CONSOLE_AT, SIGNED_IMAGE_TYPE_PROGRAM, length);
            CHECK_FALSE(Finds("console"));
            CHECK_FALSE(Finds("sd-card"));

            PutHeader(HYPERVISOR_HDR_SIGNED, SIGNED_IMAGE_TYPE_HYPERVISOR, length);
            CHECK_FALSE(Finds("console"));
            PutHeader(HYPERVISOR_HDR_SIGNED, SIGNED_IMAGE_TYPE_HYPERVISOR, HYPERVISOR_LENGTH);
        }
    }

    TEST(BootBundleTests, ACutBundleLosesOnlyWhatWasCut)
    {
        CHECK_TRUE(Finds("console", SD_CARD_AT + SD_CARD_LENGTH - 1));
        CHECK_FALSE(Finds("sd-card", SD_CARD_AT + SD_CARD_LENGTH - 1));
        CHECK_FALSE(Finds("console", SIGNED_IMAGE_HEADER_SIZE));
        CHECK_FALSE(Finds("console", 0));
    }
}
