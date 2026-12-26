// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/sd_card_setup.h"

#include "devices/gpio.h"
#include "devices/log.h"
#include "platform/gpu_mailbox_messages.h"
#include "platform/kernel_command_line.h"
#include "platform/platform_info.h"
#include "uapi/sd_card.h"

namespace
{
    uint32_t sd_clock_hz = 0;

    uint32_t ControllerClockHz()
    {
        if (sd_clock_hz != 0)
        {
            return sd_clock_hz;
        }

        //  The Pi 4's card is on EMMC2, whose clock is its own; the Pi 3's SDHOST runs from SOC_CORE; the other
        //      boards' SD controllers run from EMMC's.

        MailboxClockIdentifiers clock = MailboxClockIdentifiers::EMMC;

        switch (GetPlatformInfo().GetEMMCControllerType())
        {
        case EMMCControllerType::BCM2711_EMMC2:
            clock = MailboxClockIdentifiers::EMMC2;
            break;

        case EMMCControllerType::BCM2835_SDHOST:
            clock = MailboxClockIdentifiers::SOC_CORE;
            break;

        default:
            break;
        }
        GPUMailbox mailbox(GetPlatformInfo().GetMailboxRegisterBase());
        GetClockRateTag clock_rate_tag(clock);
        GPUMailboxPropertyMessage message(clock_rate_tag);

        mailbox.sendMessage(message);

        const uint32_t rate = clock_rate_tag.GetRateInHz();

        LogInfo("SD card: controller clock %u Hz\n", rate);

        //  Not replaced by a default: a guessed base clock is how a card works on one board and corrupts on another.

        if ((rate < 25000000) || (rate > 1000000000))
        {
            LogError("SD card: implausible controller clock rate from the mailbox: %u Hz\n", rate);
        }

        sd_clock_hz = rate;

        return rate;
    }
}

void PrepareSDCardPins()
{
    GPIO gpio;

    switch (GetPlatformInfo().GetEMMCControllerType())
    {
    case EMMCControllerType::BCM2835_SDHOST:
        //  SDHOST is GPIO 48-53 ALT0.  GPIO 34-39 stay as they are: the WiFi driver sets them (P3-2b).
        for (uint8_t pin = 48; pin <= 53; pin++)
        {
            gpio.SetPinFunction(pin, GPIOPinFunction::Alt0);
        }
        return;

    case EMMCControllerType::BCM2712_SDHCI:
        return;

    case EMMCControllerType::BCM2837_ARASAN:
    case EMMCControllerType::BCM2711_EMMC2:
        for (uint8_t pin = 34; pin <= 39; pin++)
        {
            gpio.SetPinFunction(pin, GPIOPinFunction::Input);
        }

        for (uint8_t pin = 48; pin <= 53; pin++)
        {
            gpio.SetPinFunction(pin, GPIOPinFunction::Alt3);
        }
        return;
    }
}

unsigned long SDCardDriverArgument()
{
    uint32_t controller = SD_CARD_CONTROLLER_BCM2711;

    switch (GetPlatformInfo().GetEMMCControllerType())
    {
    case EMMCControllerType::BCM2837_ARASAN:
        controller = SD_CARD_CONTROLLER_BCM2837;
        break;

    case EMMCControllerType::BCM2711_EMMC2:
        controller = SD_CARD_CONTROLLER_BCM2711;
        break;

    case EMMCControllerType::BCM2712_SDHCI:
        controller = SD_CARD_CONTROLLER_BCM2712;
        break;

    case EMMCControllerType::BCM2835_SDHOST:
        controller = SD_CARD_CONTROLLER_BCM2835_SDHOST;
        break;
    }

    return SD_CARD_ARGUMENT(controller, ControllerClockHz(), KernelCommandLine::HighSpeedBus(KernelCommandLine::SD_SPEED_SETTING));
}
