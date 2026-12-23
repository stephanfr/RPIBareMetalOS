// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <string.h>

#include "../../userland/drivers/usb/usb_hub.cpp"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UsbHubDescriptorTests)
    {};

    TEST_GROUP(UsbHubPortStatusTests)
    {};

    TEST_GROUP(UsbSpeedRuleTests)
    {};

    TEST_GROUP(UsbPortPathTests)
    {};
#pragma GCC diagnostic pop

    TEST(UsbHubDescriptorTests, PortsAndPowerOnTimeAreRead)
    {
        //  An 8-port hub, 50 two-millisecond units from power-on to power-good.

        constexpr uint8_t bytes[] = {9, 0x29, 8, 0x09, 0x00, 50, 0, 0x00, 0xFF};

        const UsbHubDescriptor descriptor = ParseHubDescriptor(bytes, sizeof(bytes));

        CHECK_TRUE(descriptor.valid_);
        CHECK_EQUAL(8U, descriptor.ports_);
        CHECK_EQUAL(100U, descriptor.power_on_to_good_ms_);
    }

    TEST(UsbHubDescriptorTests, ShortWrongTypeOrPortlessDescriptorsAreNotValidAndPortsAreCapped)
    {
        constexpr uint8_t good[] = {7, 0x29, 4, 0, 0, 10, 0};
        uint8_t bytes[sizeof(good)];

        CHECK_FALSE(ParseHubDescriptor(good, 6).valid_);

        memcpy(bytes, good, sizeof(bytes));
        bytes[1] = 0x02;
        CHECK_FALSE(ParseHubDescriptor(bytes, sizeof(bytes)).valid_);

        memcpy(bytes, good, sizeof(bytes));
        bytes[2] = 0;
        CHECK_FALSE(ParseHubDescriptor(bytes, sizeof(bytes)).valid_);

        memcpy(bytes, good, sizeof(bytes));
        bytes[0] = 6;
        CHECK_FALSE(ParseHubDescriptor(bytes, sizeof(bytes)).valid_);

        memcpy(bytes, good, sizeof(bytes));
        bytes[2] = 200;
        CHECK_EQUAL(static_cast<uint32_t>(USB_HUB_MAX_PORTS), ParseHubDescriptor(bytes, sizeof(bytes)).ports_);
    }

    TEST(UsbHubPortStatusTests, StatusAndChangeBitsAreDecoded)
    {
        //  Connected, enabled, powered, high speed; connection and reset changed.

        constexpr uint8_t bytes[] = {0x03, 0x05, 0x11, 0x00};

        const UsbHubPortStatus status = DecodeHubPortStatus(bytes, sizeof(bytes));

        CHECK_TRUE(status.valid_);
        CHECK_TRUE(status.connected_);
        CHECK_TRUE(status.enabled_);
        CHECK_TRUE(status.powered_);
        CHECK_FALSE(status.over_current_);
        CHECK_FALSE(status.resetting_);
        CHECK_EQUAL(static_cast<uint32_t>(USB_HUB_SPEED_HIGH), status.speed_);
        CHECK_TRUE(status.connection_changed_);
        CHECK_TRUE(status.reset_changed_);
        CHECK_FALSE(status.enable_changed_);
        CHECK_FALSE(status.suspend_changed_);
        CHECK_FALSE(status.over_current_changed_);
    }

    TEST(UsbHubPortStatusTests, TheSpeedBitsGiveLowFullOrHigh)
    {
        constexpr uint8_t full[] = {0x01, 0x01, 0, 0};
        constexpr uint8_t low[] = {0x01, 0x03, 0, 0};
        constexpr uint8_t high[] = {0x01, 0x05, 0, 0};

        CHECK_EQUAL(static_cast<uint32_t>(USB_HUB_SPEED_FULL), DecodeHubPortStatus(full, 4).speed_);
        CHECK_EQUAL(static_cast<uint32_t>(USB_HUB_SPEED_LOW), DecodeHubPortStatus(low, 4).speed_);
        CHECK_EQUAL(static_cast<uint32_t>(USB_HUB_SPEED_HIGH), DecodeHubPortStatus(high, 4).speed_);
    }

    TEST(UsbHubPortStatusTests, OverCurrentResettingAndEveryChangeBitAreDecoded)
    {
        constexpr uint8_t bytes[] = {0x18, 0x00, 0x1E, 0x00};

        const UsbHubPortStatus status = DecodeHubPortStatus(bytes, sizeof(bytes));

        CHECK_FALSE(status.connected_);
        CHECK_TRUE(status.over_current_);
        CHECK_TRUE(status.resetting_);
        CHECK_FALSE(status.connection_changed_);
        CHECK_TRUE(status.enable_changed_);
        CHECK_TRUE(status.suspend_changed_);
        CHECK_TRUE(status.over_current_changed_);
        CHECK_TRUE(status.reset_changed_);
    }

    TEST(UsbHubPortStatusTests, AShortReplyIsNotValid)
    {
        constexpr uint8_t bytes[] = {0x03, 0x05, 0x11};

        CHECK_FALSE(DecodeHubPortStatus(bytes, sizeof(bytes)).valid_);
        CHECK_FALSE(DecodeHubPortStatus(bytes, 0).valid_);
    }

    TEST(UsbSpeedRuleTests, EveryDeviceAndParentSpeedCombination)
    {
        //  The root port.

        CHECK_TRUE(UsbSpeedSupported(USB_HUB_SPEED_HIGH, false, 0));
        CHECK_TRUE(UsbSpeedSupported(USB_HUB_SPEED_FULL, false, 0));
        CHECK_FALSE(UsbSpeedSupported(USB_HUB_SPEED_LOW, false, 0));

        //  Behind a high-speed hub: full speed would need split transactions.

        CHECK_TRUE(UsbSpeedSupported(USB_HUB_SPEED_HIGH, true, USB_HUB_SPEED_HIGH));
        CHECK_FALSE(UsbSpeedSupported(USB_HUB_SPEED_FULL, true, USB_HUB_SPEED_HIGH));
        CHECK_FALSE(UsbSpeedSupported(USB_HUB_SPEED_LOW, true, USB_HUB_SPEED_HIGH));

        //  Behind a full-speed hub, as QEMU's usb-hub is: everything runs at full speed, no splits.

        CHECK_TRUE(UsbSpeedSupported(USB_HUB_SPEED_HIGH, true, USB_HUB_SPEED_FULL));
        CHECK_TRUE(UsbSpeedSupported(USB_HUB_SPEED_FULL, true, USB_HUB_SPEED_FULL));
        CHECK_FALSE(UsbSpeedSupported(USB_HUB_SPEED_LOW, true, USB_HUB_SPEED_FULL));

        CHECK_FALSE(UsbSpeedSupported(7, false, 0));
    }

    TEST(UsbPortPathTests, PathsGrowOnePortAtATime)
    {
        char root[16];
        char hub[16];
        char device[16];

        CHECK_TRUE(UsbPortPath(nullptr, 0, root, sizeof(root)));
        STRCMP_EQUAL("1", root);
        CHECK_TRUE(UsbPortPath(root, 1, hub, sizeof(hub)));
        STRCMP_EQUAL("1.1", hub);
        CHECK_TRUE(UsbPortPath(hub, 15, device, sizeof(device)));
        STRCMP_EQUAL("1.1.15", device);
    }

    TEST(UsbPortPathTests, APathThatWouldNotFitIsRefused)
    {
        char path[6];

        CHECK_TRUE(UsbPortPath("1.2", 3, path, sizeof(path)));  //  "1.2.3" and its terminator: exactly 6
        STRCMP_EQUAL("1.2.3", path);
        CHECK_FALSE(UsbPortPath("1.2", 13, path, sizeof(path)));
        CHECK_FALSE(UsbPortPath(nullptr, 0, path, 1));
    }
}
