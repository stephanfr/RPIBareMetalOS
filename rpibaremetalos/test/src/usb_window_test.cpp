// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "hypervisor_mmio.h"

#include "hypervisor_config.h"

namespace
{
    constexpr uint64_t WINDOW_BASE = 0x200000;
    constexpr uint64_t WINDOW_SIZE = 0x10000;
    constexpr uint64_t MAX = HYPERVISOR_USB_MAX_TRANSFER;
    constexpr uint64_t BUS_ALIAS = HYPERVISOR_USB_BUS_ALIAS;

    //  A bus address for a physical address inside the window.

    uint64_t Bus(uint64_t physical)
    {
        return BUS_ALIAS | physical;
    }

    //  A channel's live registers: halted, with a DMA address and transfer size inside the window.

    HypervisorUsbChannelLive Idle()
    {
        return {0, 0, (uint32_t)Bus(WINDOW_BASE)};
    }

    HypervisorUsbChannelLive Enabled()
    {
        return {0x80000000u, 0, (uint32_t)Bus(WINDOW_BASE)};
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UsbFilterTests)
    {
        HypervisorMmioAccess access{};
        uint64_t value = 0;

        uint32_t Filter(uint64_t offset, uint32_t size, bool write, uint64_t written = 0,
                        const HypervisorUsbChannelLive &live = Idle(), uint64_t window_size = WINDOW_SIZE)
        {
            access.size = size;
            access.write = write ? 1 : 0;
            access.reg = 0;
            access.sign_extend = 0;
            access.register_64 = 0;
            value = written;

            return HypervisorUsbFilter(WINDOW_BASE, window_size, offset, &access, &value, &live);
        }
    };
#pragma GCC diagnostic pop

    TEST(UsbFilterTests, WideMisalignedAndOutOfRangeAccessesAreRefused)
    {
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x040, 8, false));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x042, 4, false));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x041, 2, true, 0));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x1000, 4, false));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x1000, 4, true, 0));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0xFFC, 4, true, 0));
    }

    TEST(UsbFilterTests, DeviceModeRegistersAreRefused)
    {
        for (uint64_t offset = 0x800; offset < 0xE00; offset += 4)
        {
            CHECK_EQUAL(HYP_USB_REFUSE, Filter(offset, 4, false));
            CHECK_EQUAL(HYP_USB_REFUSE, Filter(offset, 4, true, 0));
        }

        CHECK_EQUAL(HYP_USB_PASS, Filter(0x7FC, 4, false));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0xE00, 4, false));
    }

    TEST(UsbFilterTests, DeviceModeDescriptorDmaAndSoftResetsAreRefused)
    {
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x00C, 4, true, 1u << 30)); //  FORCEDEVMODE
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x00C, 4, true, 1u << 29));   //  FORCEHOSTMODE
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x010, 4, true, 1u << 0));  //  CSFTRST
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x010, 4, true, 1u << 1));  //  HSFTRST
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x010, 4, true, 1u << 4));    //  RXFFLSH
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x400, 4, true, 1u << 23)); //  DESCDMA
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x400, 4, true, 0));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x41C, 4, true, 0));        //  HFLBADDR
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x41C, 4, false));
    }

    TEST(UsbFilterTests, SplitTransactionsAndDescriptorDmaAreRefused)
    {
        for (uint64_t channel = 0; channel < 8; channel++)
        {
            const uint64_t base = 0x500 + 0x20 * channel;

            CHECK_EQUAL(HYP_USB_REFUSE, Filter(base + 0x04, 4, true, 1u << 31)); //  HCSPLTn.SPLTENA
            CHECK_EQUAL(HYP_USB_PASS, Filter(base + 0x04, 4, true, 0));
            CHECK_EQUAL(HYP_USB_REFUSE, Filter(base + 0x1C, 4, true, 0));        //  HCDMABn
            CHECK_EQUAL(HYP_USB_PASS, Filter(base + 0x1C, 4, false));
        }
    }

    TEST(UsbFilterTests, ChannelsThatDoNotExistAreRefused)
    {
        for (uint64_t offset = 0x600; offset < 0x800; offset += 4)
        {
            CHECK_EQUAL(HYP_USB_PASS, Filter(offset, 4, false));
            CHECK_EQUAL(HYP_USB_REFUSE, Filter(offset, 4, true, 0));
        }
    }

    TEST(UsbFilterTests, ADmaAddressMustBeAlignedInsideTheWindowAndInTheBusAlias)
    {
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x514, 4, true, Bus(WINDOW_BASE)));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x514, 4, true, Bus(WINDOW_BASE + WINDOW_SIZE - 2 * MAX)));

        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, WINDOW_BASE)); //  no bus alias
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, Bus(WINDOW_BASE) + 2)); //  unaligned
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, Bus(WINDOW_BASE - 4))); //  below the window
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, Bus(WINDOW_BASE + WINDOW_SIZE - 2 * MAX + 4))); //  in the margin
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, Bus(WINDOW_BASE + WINDOW_SIZE))); //  past the window
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, 0x100000000ull | Bus(WINDOW_BASE))); //  past 4 GB
    }

    TEST(UsbFilterTests, ATransferSizeMustFitTheMaximumAndThePacketCount)
    {
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x510, 4, true, MAX));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x510, 4, true, (MAX / HYPERVISOR_USB_MAX_PACKET) << 19));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x510, 4, true, MAX | ((MAX / HYPERVISOR_USB_MAX_PACKET) << 19)));

        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x510, 4, true, MAX + 1));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x510, 4, true, (MAX / HYPERVISOR_USB_MAX_PACKET + 1) << 19));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x510, 4, true, 0x7FFFFu));
    }

    TEST(UsbFilterTests, ADmaOrSizeWriteWhileTheChannelIsEnabledIsRefused)
    {
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, Bus(WINDOW_BASE), Enabled()));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x510, 4, true, 8, Enabled()));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x514, 4, true, Bus(WINDOW_BASE), Idle()));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x510, 4, true, 8, Idle()));
    }

    TEST(UsbFilterTests, AnEnableNeedsAPacketSizeInsideTheLimitAndLiveValuesInsideTheWindow)
    {
        const uint64_t enable = 1u << 31;

        CHECK_EQUAL(HYP_USB_PASS, Filter(0x500, 4, true, enable | 512, Idle()));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x500, 4, true, enable | 513, Idle()));

        //  A reset controller's live DMA address is 0, which is outside the window.

        HypervisorUsbChannelLive reset = {0, 0, 0};
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x500, 4, true, enable | 64, reset));

        //  No window at all: every enable is refused.

        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x500, 4, true, enable | 64, Idle(), 0));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x514, 4, true, Bus(WINDOW_BASE), Idle(), 0));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x510, 4, true, 8, Idle(), 0));
    }

    TEST(UsbFilterTests, AnyChannelWriteWithAnOversizedPacketIsRefused)
    {
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x500, 4, true, 513));
        CHECK_EQUAL(HYP_USB_REFUSE, Filter(0x500, 4, true, (1u << 31) | 513));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x500, 4, true, 512));
    }

    TEST(UsbFilterTests, AHaltOfARunningChannelPassesAndOfAnIdleChannelIsIgnored)
    {
        const uint64_t halt = 1u << 30;

        CHECK_EQUAL(HYP_USB_PASS, Filter(0x500, 4, true, halt, Enabled()));
        CHECK_EQUAL(HYP_USB_IGNORE, Filter(0x500, 4, true, halt, Idle()));
        CHECK_EQUAL(HYP_USB_IGNORE, Filter(0x500, 4, true, halt | 64, Idle()));
    }

    TEST(UsbFilterTests, ReadsPass)
    {
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x040, 4, false));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x500, 4, false));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x514, 4, false));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x510, 4, false));
        CHECK_EQUAL(HYP_USB_PASS, Filter(0x41C, 4, false));
    }
} // namespace
