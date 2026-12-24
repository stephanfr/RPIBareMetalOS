// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <string.h>

#include "../../userland/drivers/usb/usb_descriptors.cpp"

namespace
{
    //  QEMU's usb-storage, as it describes itself: a USB 2.0 device leaving its class to its interface.

    constexpr uint8_t STICK_DEVICE[] = {18, 1, 0x00, 0x02, 0, 0, 0, 64, 0xF4, 0x46, 0x01, 0x00, 0x00, 0x00, 1, 2, 3, 1};

    //  One configuration: a mass-storage BOT interface with a bulk IN (0x81) and a bulk OUT (0x02) endpoint.

    constexpr uint8_t STICK_CONFIGURATION[] = {9, 2, 32, 0, 1, 1, 0, 0xC0, 50,
                                               9, 4, 0, 0, 2, 0x08, 0x06, 0x50, 0,
                                               7, 5, 0x81, 2, 0x00, 0x02, 0,
                                               7, 5, 0x02, 2, 0x00, 0x02, 0};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UsbDeviceDescriptorTests)
    {};

    TEST_GROUP(UsbConfigurationDescriptorTests)
    {};
#pragma GCC diagnostic pop

    TEST(UsbDeviceDescriptorTests, EveryFieldIsReadLittleEndian)
    {
        const UsbDeviceDescriptor descriptor = ParseDeviceDescriptor(STICK_DEVICE, sizeof(STICK_DEVICE));

        CHECK_TRUE(descriptor.valid_);
        CHECK_EQUAL(0x0200, descriptor.usb_version_);
        CHECK_EQUAL(0, descriptor.class_);
        CHECK_EQUAL(64, descriptor.max_packet_0_);
        CHECK_EQUAL(0x46F4, descriptor.vendor_id_);
        CHECK_EQUAL(0x0001, descriptor.product_id_);
        CHECK_EQUAL(1, descriptor.configurations_);
    }

    TEST(UsbDeviceDescriptorTests, ATruncatedOrMislabelledDescriptorIsNotValid)
    {
        uint8_t bytes[sizeof(STICK_DEVICE)];

        for (uint32_t length = 0; length < sizeof(STICK_DEVICE); length++)
        {
            CHECK_FALSE(ParseDeviceDescriptor(STICK_DEVICE, length).valid_);
        }

        memcpy(bytes, STICK_DEVICE, sizeof(bytes));
        bytes[1] = USB_DESCRIPTOR_CONFIGURATION;
        CHECK_FALSE(ParseDeviceDescriptor(bytes, sizeof(bytes)).valid_);

        memcpy(bytes, STICK_DEVICE, sizeof(bytes));
        bytes[0] = 17;
        CHECK_FALSE(ParseDeviceDescriptor(bytes, sizeof(bytes)).valid_);
    }

    TEST(UsbConfigurationDescriptorTests, TheTotalLengthComesFromTheFirstNineBytes)
    {
        CHECK_EQUAL(32, ConfigurationTotalLength(STICK_CONFIGURATION, 9));
        CHECK_EQUAL(0, ConfigurationTotalLength(STICK_CONFIGURATION, 8));
        CHECK_EQUAL(0, ConfigurationTotalLength(STICK_DEVICE, sizeof(STICK_DEVICE)));
    }

    TEST(UsbConfigurationDescriptorTests, AMassStorageInterfaceAndItsBulkEndpointsAreFound)
    {
        const UsbConfiguration configuration = ParseConfiguration(STICK_CONFIGURATION, sizeof(STICK_CONFIGURATION));

        CHECK_TRUE(configuration.valid_);
        CHECK_EQUAL(1, configuration.value_);
        CHECK_EQUAL(32, configuration.total_length_);
        CHECK_EQUAL(1U, configuration.interface_count_);
        CHECK_EQUAL(0x08, configuration.interfaces_[0].class_);
        CHECK_EQUAL(0x06, configuration.interfaces_[0].subclass_);
        CHECK_EQUAL(0x50, configuration.interfaces_[0].protocol_);
        CHECK_EQUAL(0x81, configuration.interfaces_[0].bulk_in_.address_);
        CHECK_EQUAL(512, configuration.interfaces_[0].bulk_in_.max_packet_);
        CHECK_EQUAL(0x02, configuration.interfaces_[0].bulk_out_.address_);
        CHECK_EQUAL(512, configuration.interfaces_[0].bulk_out_.max_packet_);
    }

    TEST(UsbConfigurationDescriptorTests, EndpointsBelongToTheInterfaceBeforeThemAndUnknownDescriptorsAreSkipped)
    {
        //  An endpoint before any interface, a class-specific descriptor (0x24), an interrupt endpoint, an alternate
        //      setting whose endpoints are not the first interface's, then a second interface.

        constexpr uint8_t bytes[] = {9, 2, 69, 0, 2, 1, 0, 0x80, 50,
                                     7, 5, 0x83, 2, 0x40, 0x00, 0,
                                     9, 4, 0, 0, 2, 0x08, 0x06, 0x50, 0,
                                     5, 0x24, 0, 0x10, 0x01,
                                     7, 5, 0x84, 3, 0x08, 0x00, 10,
                                     7, 5, 0x81, 2, 0x40, 0x00, 0,
                                     9, 4, 0, 1, 1, 0x08, 0x06, 0x62, 0,
                                     7, 5, 0x02, 2, 0x40, 0x00, 0,
                                     9, 4, 1, 0, 0, 0x03, 0x01, 0x01, 0};

        static_assert(sizeof(bytes) == 69, "wTotalLength is the whole buffer");

        const UsbConfiguration configuration = ParseConfiguration(bytes, sizeof(bytes));

        CHECK_TRUE(configuration.valid_);
        CHECK_EQUAL(2U, configuration.interface_count_);
        CHECK_EQUAL(0x81, configuration.interfaces_[0].bulk_in_.address_);
        CHECK_EQUAL(64, configuration.interfaces_[0].bulk_in_.max_packet_);
        CHECK_EQUAL(0, configuration.interfaces_[0].bulk_out_.address_);
        CHECK_EQUAL(1, configuration.interfaces_[1].number_);
        CHECK_EQUAL(0x03, configuration.interfaces_[1].class_);
    }

    TEST(UsbConfigurationDescriptorTests, ATruncatedDescriptorEndsTheWalkAndKeepsWhatCameBefore)
    {
        //  The buffer ends inside the second endpoint, and wTotalLength claims more than arrived.

        const UsbConfiguration cut = ParseConfiguration(STICK_CONFIGURATION, sizeof(STICK_CONFIGURATION) - 3);

        CHECK_TRUE(cut.valid_);
        CHECK_EQUAL(1U, cut.interface_count_);
        CHECK_EQUAL(0x81, cut.interfaces_[0].bulk_in_.address_);
        CHECK_EQUAL(0, cut.interfaces_[0].bulk_out_.address_);

        //  A descriptor claiming a length of 0 or 1 would never advance the walk.

        uint8_t looping[sizeof(STICK_CONFIGURATION)];

        memcpy(looping, STICK_CONFIGURATION, sizeof(looping));
        looping[18] = 0;
        CHECK_EQUAL(1U, ParseConfiguration(looping, sizeof(looping)).interface_count_);
        CHECK_EQUAL(0, ParseConfiguration(looping, sizeof(looping)).interfaces_[0].bulk_in_.address_);

        looping[18] = 1;
        CHECK_EQUAL(0, ParseConfiguration(looping, sizeof(looping)).interfaces_[0].bulk_in_.address_);

        //  Descriptors too short for their type stop the walk rather than being read past their end.

        memcpy(looping, STICK_CONFIGURATION, sizeof(looping));
        looping[9] = 5;
        CHECK_EQUAL(0U, ParseConfiguration(looping, sizeof(looping)).interface_count_);
    }

    TEST(UsbConfigurationDescriptorTests, WTotalLengthShorterThanTheBufferBoundsTheWalk)
    {
        uint8_t bytes[sizeof(STICK_CONFIGURATION)];

        memcpy(bytes, STICK_CONFIGURATION, sizeof(bytes));
        bytes[2] = 25; //  ends after the first endpoint

        const UsbConfiguration configuration = ParseConfiguration(bytes, sizeof(bytes));

        CHECK_EQUAL(0x81, configuration.interfaces_[0].bulk_in_.address_);
        CHECK_EQUAL(0, configuration.interfaces_[0].bulk_out_.address_);
    }

    TEST(UsbConfigurationDescriptorTests, ANonConfigurationOrTooShortHeaderIsNotValid)
    {
        CHECK_FALSE(ParseConfiguration(STICK_DEVICE, sizeof(STICK_DEVICE)).valid_);
        CHECK_FALSE(ParseConfiguration(STICK_CONFIGURATION, 8).valid_);

        uint8_t bytes[sizeof(STICK_CONFIGURATION)];

        memcpy(bytes, STICK_CONFIGURATION, sizeof(bytes));
        bytes[2] = 8; //  wTotalLength shorter than the configuration descriptor itself
        CHECK_FALSE(ParseConfiguration(bytes, sizeof(bytes)).valid_);
    }

    TEST(UsbConfigurationDescriptorTests, InterfacesPastTheLimitAreLeftOut)
    {
        uint8_t bytes[9 + 9 * (USB_MAX_INTERFACES + 2)] = {9, 2, 0, 0, 6, 1, 0, 0x80, 50};

        bytes[2] = sizeof(bytes);

        for (uint32_t i = 0; i < USB_MAX_INTERFACES + 2; i++)
        {
            uint8_t *interface = &bytes[9 + 9 * i];

            interface[0] = 9;
            interface[1] = USB_DESCRIPTOR_INTERFACE;
            interface[2] = static_cast<uint8_t>(i);
            interface[5] = 0xFF;
        }

        const UsbConfiguration configuration = ParseConfiguration(bytes, sizeof(bytes));

        CHECK_EQUAL(static_cast<uint32_t>(USB_MAX_INTERFACES), configuration.interface_count_);
        CHECK_EQUAL(USB_MAX_INTERFACES - 1, configuration.interfaces_[USB_MAX_INTERFACES - 1].number_);
    }
}
