// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The controllers that differ from standard SDHCI 3.0, and SdhciHost::Create(), which picks one by the controller the
//      kernel names.  A new controller is a subclass here and a case in Create(); nothing else asks which it is.
//
//  SdHost::Create() is the SD card driver's entry: SDHCI controllers go to SdhciHost::Create(), and a controller
//      that is not SDHCI (the Pi 3's SDHOST) has its own host class.

#include "sd_host.h"
#include "sdhci.h"
#include "sdhost_host.h"

#include "system_calls.h"

namespace
{
    //  The BCM2837's Arasan (SDHCI 2.0) powers its bus itself.

    class Bcm2837Sdhci final : public SdhciHost
    {
    public:
        Bcm2837Sdhci(uint32_t device, uint64_t registers, uint32_t host_clock_hz)
            : SdhciHost(device, registers, host_clock_hz)
        {
        }

    private:
        void ApplyBusPower() const override
        {
        }
    };

    //  The BCM2712's controllers carry a configuration block after the standard registers, which routes the SD card
    //      slot's pins and its card-detect.

    class Bcm2712Sdhci final : public SdhciHost
    {
    private:
        static constexpr uint32_t CONTROL1_RESET_BYTE = 0x2F;
        static constexpr uint32_t SDIO_CFG_CTRL = 0x400;
        static constexpr uint32_t SDIO_CFG_PIN_SEL = 0x444;
        static constexpr uint32_t SDCD_N_TEST_EN = 1u << 31;
        static constexpr uint32_t SDCD_N_TEST_LEV = 1u << 30;
        static constexpr uint32_t PIN_SEL_MASK = 0x3;
        static constexpr uint32_t PIN_SEL_SD = 1u << 1;

    public:
        Bcm2712Sdhci(uint32_t device, uint64_t registers, uint32_t host_clock_hz)
            : SdhciHost(device, registers, host_clock_hz)
        {
        }

        //  Card-detect is forced to present: the board booted from the card.

        void UseSdCardSlot() const override
        {
            Write(SDIO_CFG_CTRL, (Read(SDIO_CFG_CTRL) & ~SDCD_N_TEST_LEV) | SDCD_N_TEST_EN);
            Write(SDIO_CFG_PIN_SEL, (Read(SDIO_CFG_PIN_SEL) & ~PIN_SEL_MASK) | PIN_SEL_SD);
        }

    private:
        //  The reset needs the internal clock running, so it is the reset byte alone.

        void SoftwareReset() const override
        {
            DeviceWrite8(Registers() + CONTROL1_RESET_BYTE, 0x01);
        }
    };
} // namespace

SdhciHost *SdhciHost::Create(uint32_t controller, uint32_t device, uint64_t registers, uint32_t host_clock_hz)
{
    switch (controller)
    {
    case SD_CARD_CONTROLLER_BCM2837:
    {
        static Bcm2837Sdhci host(device, registers, host_clock_hz);
        return &host;
    }

    case SD_CARD_CONTROLLER_BCM2711: //  the legacy controller and EMMC2 are standard
    {
        static SdhciHost host(device, registers, host_clock_hz);
        return &host;
    }

    case SD_CARD_CONTROLLER_BCM2712:
    {
        static Bcm2712Sdhci host(device, registers, host_clock_hz);
        return &host;
    }

    default:
        return nullptr;
    }
}

SdHost *SdHost::Create(uint32_t controller, uint32_t device, uint64_t registers, uint32_t host_clock_hz)
{
    switch (controller)
    {
    case SD_CARD_CONTROLLER_BCM2835_SDHOST:
    {
        static SdhostHost host(device, registers, host_clock_hz);
        return &host;
    }

    default:
        return SdhciHost::Create(controller, device, registers, host_clock_hz);
    }
}
