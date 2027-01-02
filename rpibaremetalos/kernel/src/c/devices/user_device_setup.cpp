// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/user_device_setup.h"

#include <atomic>

#include "devices/rng_proxy.h"
#include "devices/sd_card_setup.h"
#include "devices/usb_chip.h"
#include "devices/video/screen.h"
#include "devices/wifi_chip.h"

namespace
{
    struct Setup
    {
        UserDeviceId id_;
        bool (*present_)() = nullptr;               //  null: on every board
        unsigned long (*argument_)() = nullptr;     //  null: 0
        void (*reset_)() = nullptr;                 //  null: none
    };

#ifdef WITH_TESTS
    minstd::atomic<unsigned long> test_timer_flags{0};

    unsigned long TestTimerArgument()
    {
        return 19 | (test_timer_flags.exchange(0) << 8);
    }
#endif

    constexpr Setup SETUPS[] = {
#ifdef WITH_TESTS
        {.id_ = UserDeviceId::TEST_TIMER, .argument_ = TestTimerArgument},
#endif
        {.id_ = UserDeviceId::HW_RNG, .present_ = HardwareRNGPresent},
        {.id_ = UserDeviceId::CONSOLE_UART},
        {.id_ = UserDeviceId::SD_CARD, .argument_ = SDCardDriverArgument},
        {.id_ = UserDeviceId::WIFI_SDIO, .present_ = WiFiPresent, .argument_ = WiFiDriverArgument, .reset_ = CycleWiFiPower},
        {.id_ = UserDeviceId::USB, .present_ = UsbPresent, .argument_ = UsbDriverArgument, .reset_ = CycleUsbPower},
        {.id_ = UserDeviceId::FRAMEBUFFER, .present_ = ScreenPresent, .argument_ = VideoDriverArgument},
    };

    constexpr bool SetupsAreInOrder()
    {
        uint32_t next = 0;

        for (const Setup &setup : SETUPS)
        {
            if (static_cast<uint32_t>(setup.id_) != next++)
            {
                return false;
            }
        }

        return next == static_cast<uint32_t>(UserDeviceId::COUNT);
    }

    static_assert(SetupsAreInOrder(), "one per device, in UserDeviceId's order");

    const Setup &SetupOf(UserDeviceId id)
    {
        return SETUPS[static_cast<uint32_t>(id)];
    }
} // namespace

bool UserDevicePresent(UserDeviceId id)
{
    return (SetupOf(id).present_ == nullptr) || SetupOf(id).present_();
}

unsigned long UserDeviceArgument(UserDeviceId id)
{
    return (SetupOf(id).argument_ != nullptr) ? SetupOf(id).argument_() : 0;
}

bool HasUserDeviceReset(UserDeviceId id)
{
    return SetupOf(id).reset_ != nullptr;
}

void ResetUserDevice(UserDeviceId id)
{
    if (SetupOf(id).reset_ != nullptr)
    {
        SetupOf(id).reset_();
    }
}

#ifdef WITH_TESTS
void SetTestTimerFlags(unsigned long flags)
{
    test_timer_flags.store(flags);
}
#endif
