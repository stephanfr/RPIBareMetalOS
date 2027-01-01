// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/wifi_chip.h"

#include "devices/gpio.h"
#include "devices/log.h"
#include "platform/kernel_command_line.h"
#include "platform/address_space_layout.h"
#include "platform/firmware_device_tree.h"
#include "platform/gpu_mailbox_messages.h"
#include "platform/hypervisor.h"
#include "platform/platform_info.h"
#include "task/tasks.h"
#include "uapi/sd_card.h"

namespace
{
    //  The pin facts are Circle's (addon/wlan), confirmed against the boards' device trees where those say.

    constexpr uint8_t RPI4_FIRST_PIN = 34;     //  34 clock, 35 command, 36-39 data: ALT3, pull-ups but on the clock
    constexpr uint8_t RPI4_LAST_PIN = 39;
    constexpr uint8_t RPI4_SD_FIRST_PIN = 48;  //  where the legacy controller drives the SD card under QEMU
    constexpr uint8_t RPI4_SD_LAST_PIN = 53;
    constexpr uint32_t RPI4_PULL_NONE = 0;
    constexpr uint32_t RPI4_PULL_UP = 1;

    constexpr uint64_t BCM2712_SOC_STEPPING = 0x1001504004ULL;
    constexpr uint32_t BCM2712_STEPPING_D0 = 0x30;
    constexpr uint64_t BCM2712_PINCTRL = 0x107D504100ULL;
    constexpr uint64_t BCM2712_GPIO_DATA = 0x107D508504ULL;
    constexpr uint64_t BCM2712_GPIO_DIRECTION = 0x107D508508ULL;     //  a clear bit is an output

    constexpr uint32_t BCM2712_WL_ON_PIN = 28;
    constexpr uint32_t BCM2712_FIRST_PIN = 30;     //  30 clock, 31 command, 32-35 data
    constexpr uint32_t BCM2712_LAST_PIN = 35;
    constexpr uint32_t BCM2712_FUNCTION_OUTPUT = 0;
    constexpr uint32_t BCM2712_PULL_NONE = 0;
    constexpr uint32_t BCM2712_PULL_UP = 2;

    constexpr uint8_t RPI3_FIRST_PIN = 34;     //  34 clock, 35 command, 36-39 data: ALT3, pull-ups but on the clock
    constexpr uint8_t RPI3_LAST_PIN = 39;
    constexpr uint32_t RPI3_WL_ON_PIN = 129;   //  the expander pin the firmware drives WL_ON through
    constexpr uint32_t RPI3_PULL_NONE = 0;
    constexpr uint32_t RPI3_PULL_UP = 2;

    constexpr uint32_t WL_ON_SETTLE_MS = 150;
    constexpr uint32_t WL_OFF_MS = 50;
    constexpr const char *RPI5_SDIO_NODE = "/axi/mmc@1100000";
    constexpr const char *RPI5_WIFI_NODE = "/axi/mmc@1100000/wifi@1";
    constexpr uint32_t MAC_LENGTH = 6;

    const char *pinout = "not set up";

    volatile uint32_t &Register(uint64_t physical)
    {
        return *reinterpret_cast<volatile uint32_t *>(PhysicalToKernelVirtualAddress(physical));
    }

    void SpinMs(uint32_t milliseconds)
    {
        uint64_t frequency;
        uint64_t start;
        uint64_t now;

        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
        __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(start));

        do
        {
            __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(now));
        } while (now - start < (frequency / 1000) * milliseconds);
    }

    void SetRPI4Pull(uint8_t pin, uint32_t pull)
    {
        GPIO gpio;
        volatile uint32_t &control = (&gpio[GPIORegister::GPIO_PUP_PDN_CNTRL_REG0])[pin / 16];
        const uint32_t shift = (pin % 16) * 2;

        control = (control & ~(3U << shift)) | (pull << shift);
    }

    //  The BCM2837's pull-up/down sequence: GPPUD selects the pull, GPPUDCLK1 clocks it into the pins 32-53.

    void SetBCM2837Pulls(uint64_t pin_mask_32_to_53, uint32_t pull)
    {
        GPIO gpio;

        gpio[GPIORegister::GPPUD] = pull;
        CPUTicksDelay(150);
        gpio[GPIORegister::GPPUDCLK1] = static_cast<uint32_t>(pin_mask_32_to_53);
        CPUTicksDelay(150);
        gpio[GPIORegister::GPPUD] = 0;
        gpio[GPIORegister::GPPUDCLK1] = 0;
    }

    void PrepareRPI3()
    {
        GPIO gpio;

        for (uint8_t pin = RPI3_FIRST_PIN; pin <= RPI3_LAST_PIN; pin++)
        {
            gpio.SetPinFunction(pin, GPIOPinFunction::Alt3);
        }

        //  Pull-ups on the command and data lines, none on the clock, as on the Pi 4.

        SetBCM2837Pulls(0x3EULL << (RPI3_FIRST_PIN + 1 - 32), RPI3_PULL_UP);
        SetBCM2837Pulls(1ULL << (RPI3_FIRST_PIN - 32), RPI3_PULL_NONE);

        pinout = "BCM2837: GPIO 34-39 ALT3, WL_ON expander pin 129";
    }

    void PrepareRPI4()
    {
        GPIO gpio;

        for (uint8_t pin = RPI4_SD_FIRST_PIN; pin <= RPI4_SD_LAST_PIN; pin++)
        {
            gpio.SetPinFunction(pin, GPIOPinFunction::Input);
        }

        for (uint8_t pin = RPI4_FIRST_PIN; pin <= RPI4_LAST_PIN; pin++)
        {
            gpio.SetPinFunction(pin, GPIOPinFunction::Alt3);
            SetRPI4Pull(pin, (pin == RPI4_FIRST_PIN) ? RPI4_PULL_NONE : RPI4_PULL_UP);
        }

        pinout = "BCM2711: GPIO 34-39 ALT3, WL_ON left to the firmware";
    }

    //  The BCM2712's pin mux moved between steppings: C1 has a 4-bit function field per pin from pin 0, D0 packs
    //      only the pins it routes, from pin 24.  The pulls moved with it.

    void SetBCM2712Function(bool d0, uint32_t pin, uint32_t function)
    {
        const uint64_t offset = d0 ? ((pin < 32) ? 2 : 3) * 4 : (pin / 8) * 4;
        const uint32_t shift = d0 ? ((pin - 24) % 8) * 4 : (pin % 8) * 4;
        volatile uint32_t &select = Register(BCM2712_PINCTRL + offset);

        select = (select & ~(0xFU << shift)) | (function << shift);
    }

    void SetBCM2712Pull(bool d0, uint32_t pin, uint32_t pull)
    {
        const uint32_t index = d0 ? ((pin < 33) ? 5 : 6) : (pin + 112) / 15;
        const uint32_t shift = d0 ? ((pin - 18) % 15) * 2 : ((pin + 112) % 15) * 2;
        volatile uint32_t &pad = Register(BCM2712_PINCTRL + index * 4);

        pad = (pad & ~(3U << shift)) | (pull << shift);
    }

    void PrepareRPI5()
    {
        const uint32_t stepping_register = Register(BCM2712_SOC_STEPPING);
        const bool d0 = ((stepping_register >> 16) == 0x2712) && ((stepping_register & 0xFF) >= BCM2712_STEPPING_D0);

        SetBCM2712Function(d0, BCM2712_WL_ON_PIN, BCM2712_FUNCTION_OUTPUT);
        Register(BCM2712_GPIO_DIRECTION) = Register(BCM2712_GPIO_DIRECTION) & ~(1U << BCM2712_WL_ON_PIN);
        Register(BCM2712_GPIO_DATA) = Register(BCM2712_GPIO_DATA) | (1U << BCM2712_WL_ON_PIN);

        SpinMs(WL_ON_SETTLE_MS);

        for (uint32_t pin = BCM2712_FIRST_PIN; pin <= BCM2712_LAST_PIN; pin++)
        {
            //  C1 puts data 1 and 3 on function 3, the rest on 4; D0 puts all on 1.

            const uint32_t function = d0 ? 1 : (((pin == 33) || (pin == 35)) ? 3 : 4);

            SetBCM2712Function(d0, pin, function);
            SetBCM2712Pull(d0, pin, (pin == BCM2712_FIRST_PIN) ? BCM2712_PULL_NONE : BCM2712_PULL_UP);
        }

        pinout = d0 ? "BCM2712 D0: GPIO 30-35 function 1, WL_ON GPIO 28" : "BCM2712 C1: GPIO 30-35 functions 4 and 3, WL_ON GPIO 28";
    }

    uint32_t LegacyEmmcClockHz()
    {
        GPUMailbox mailbox(GetPlatformInfo().GetMailboxRegisterBase());
        GetClockRateTag clock_rate_tag(MailboxClockIdentifiers::EMMC);
        GPUMailboxPropertyMessage message(clock_rate_tag);

        mailbox.sendMessage(message);

        return clock_rate_tag.GetRateInHz();
    }
} // namespace

bool WiFiPresent()
{
    const RPIBoardType board = GetPlatformInfo().GetBoardType();

    return (GetPlatformInfo().GetHostType() != HostType::QEMU) &&
           ((board == RPIBoardType::RPI4) || (board == RPIBoardType::RPI5) ||
            ((board == RPIBoardType::RPI3) && GetPlatformInfo().IsRPI3BPlus()));
}

void PrepareWiFi()
{
    if (!WiFiPresent())
    {
        return;
    }

    if (GetPlatformInfo().GetBoardType() == RPIBoardType::RPI3)
    {
        PrepareRPI3();
    }
    else if (GetPlatformInfo().GetBoardType() == RPIBoardType::RPI4)
    {
        PrepareRPI4();
    }
    else
    {
        PrepareRPI5();
    }
}

const char *WiFiPinout()
{
    return pinout;
}

//  The fixed clock the controller's "clocks" names (200 MHz on the Pi 5s so far), or 0, which the driver refuses: a
//      guessed base clock that is too low would run the bus faster than asked.

static uint32_t Rpi5SdioClockHz()
{
    const DeviceTree &tree = GetFirmwareDeviceTree();
    DeviceTreeNode controller;
    DeviceTreeNode clock;
    uint32_t phandle;
    uint32_t hz;

    if (!tree.IsValid() || !tree.FindNode(RPI5_SDIO_NODE, controller) || !tree.ReadU32(controller, "clocks", phandle) ||
        !tree.FindNodeByPhandle(phandle, clock) || !tree.ReadU32(clock, "clock-frequency", hz))
    {
        LogError("WiFi: no clock rate for %s in the device tree\n", RPI5_SDIO_NODE);
        return 0;
    }

    return hz;
}

unsigned long WiFiDriverArgument()
{
    const bool high_speed = KernelCommandLine::HighSpeedBus(KernelCommandLine::WIFI_SPEED_SETTING);

    if (GetPlatformInfo().GetBoardType() == RPIBoardType::RPI5)
    {
        return SD_CARD_ARGUMENT(SD_CARD_CONTROLLER_BCM2712, Rpi5SdioClockHz(), high_speed);
    }

    if (GetPlatformInfo().GetBoardType() == RPIBoardType::RPI3)
    {
        return SD_CARD_ARGUMENT(SD_CARD_CONTROLLER_BCM2837, LegacyEmmcClockHz(), high_speed);
    }

    //  The Pi 4's legacy controller gets bus power set, as the SD card's controllers there do.

    return SD_CARD_ARGUMENT(SD_CARD_CONTROLLER_BCM2711, LegacyEmmcClockHz(), high_speed);
}

void CycleWiFiPower()
{
    using minstd::chrono::milliseconds;

    if (!WiFiPresent())
    {
        return;
    }

    if (GetPlatformInfo().GetBoardType() == RPIBoardType::RPI5)
    {
        const int64_t off = Hypervisor::WiFiPower(false);
        task::Task::GetTask().SleepFor(milliseconds(WL_OFF_MS));
        const int64_t on = Hypervisor::WiFiPower(true);
        task::Task::GetTask().SleepFor(milliseconds(WL_ON_SETTLE_MS));

        if ((off != HVC_SUCCESS) || (on != HVC_SUCCESS))
        {
            LogError("WiFi: WL_ON could not be switched: %d, %d\n", static_cast<int>(off), static_cast<int>(on));
        }

        return;
    }

    //  The Pi 3B+ and Pi 4's WL_ON is an expander pin the ARM side cannot reach; the firmware drives it.

    GPUMailbox mailbox(GetPlatformInfo().GetMailboxRegisterBase());

    SetGPIOStateTag off(RPI3_WL_ON_PIN, 0);
    GPUMailboxPropertyMessage off_message(off);

    if (!mailbox.sendMessage(off_message))
    {
        LogError("WiFi: WL_ON could not be turned off\n");
    }

    task::Task::GetTask().SleepFor(milliseconds(WL_OFF_MS));

    SetGPIOStateTag on(RPI3_WL_ON_PIN, 1);
    GPUMailboxPropertyMessage on_message(on);

    if (!mailbox.sendMessage(on_message))
    {
        LogError("WiFi: WL_ON could not be turned on\n");
    }

    task::Task::GetTask().SleepFor(milliseconds(WL_ON_SETTLE_MS));
}

bool WiFiMacAddress(uint8_t mac[6])
{
    const DeviceTree &tree = GetFirmwareDeviceTree();
    DeviceTreeNode node;
    DeviceTreeProperty property;
    uint8_t any = 0;

    if ((GetPlatformInfo().GetBoardType() != RPIBoardType::RPI5) || !tree.IsValid() || !tree.FindNode(RPI5_WIFI_NODE, node) ||
        !tree.FindProperty(node, "local-mac-address", property) || (property.length != MAC_LENGTH))
    {
        return false;
    }

    for (uint32_t i = 0; i < MAC_LENGTH; i++)
    {
        mac[i] = property.value[i];
        any |= mac[i];
    }

    return any != 0;
}
