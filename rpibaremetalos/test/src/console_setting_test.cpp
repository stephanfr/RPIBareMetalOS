// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "platform/console_setting.h"

namespace
{
    void CheckSetting(minstd::string_view text, ConsolePort port, uint32_t speed, bool speed_refused)
    {
        const ConsoleSetting setting = ParseConsoleSetting(text);

        CHECK_EQUAL(static_cast<int>(port), static_cast<int>(setting.port_));
        CHECK_EQUAL(speed, static_cast<uint32_t>(setting.baud_rate_));
        CHECK_EQUAL(speed_refused, setting.speed_refused_);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ConsoleSettingTests)
    {};

    TEST_GROUP(TimeToTransmitTests)
    {};
#pragma GCC diagnostic pop

    TEST(ConsoleSettingTests, SpeedsFrom9600To115200AreTaken)
    {
        CheckSetting("ttys0,9600", ConsolePort::UART0, 9600, false);
        CheckSetting("ttys0,14400", ConsolePort::UART0, 14400, false);
        CheckSetting("ttys0,19200", ConsolePort::UART0, 19200, false);
        CheckSetting("ttys0,38400", ConsolePort::UART0, 38400, false);
        CheckSetting("ttys0,57600", ConsolePort::UART0, 57600, false);
        CheckSetting("ttys0,115200", ConsolePort::UART0, 115200, false);
    }

    TEST(ConsoleSettingTests, AMissingSpeedIsTheDefaultWithoutComplaint)
    {
        CheckSetting("ttys0", ConsolePort::UART0, 115200, false);
    }

    TEST(ConsoleSettingTests, AnUnusableSpeedIsRefusedAndLeavesTheDefault)
    {
        CheckSetting("ttys0,4800", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,230400", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,57601", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,0", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,fast", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,-57600", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,57600n8", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,,,,,,,,,,,,,,,,,,,,,,,,57600", ConsolePort::UART0, 115200, true);
        CheckSetting("ttys0,4295024896", ConsolePort::UART0, 115200, true);        //  57600 + 2^32
        CheckSetting("ttys0,99999999999999999999999999999999999999", ConsolePort::UART0, 115200, true);
    }

    TEST(ConsoleSettingTests, ThePortIsRecognizedWhateverTheSpeed)
    {
        CheckSetting("ttyS0,57600", ConsolePort::UART0, 57600, false);
        CheckSetting("ttys1,57600", ConsolePort::UART1, 57600, false);
        CheckSetting("ttyS1", ConsolePort::UART1, 115200, false);
        CheckSetting("tty1", ConsolePort::UNKNOWN, 115200, false);
        CheckSetting("ttys01,57600", ConsolePort::UNKNOWN, 57600, false);
        CheckSetting("", ConsolePort::UNKNOWN, 115200, false);
        CheckSetting(",57600", ConsolePort::UNKNOWN, 57600, false);
    }

    TEST(TimeToTransmitTests, CountsTenBitsACharacter)
    {
        CHECK_EQUAL(1000000, TimeToTransmit(960, 9600).count());
        CHECK_EQUAL(33333, TimeToTransmit(32, 9600).count());
        CHECK_EQUAL(1422222, TimeToTransmit(16384, 115200).count());
        CHECK_EQUAL(34133333, TimeToTransmit(2 * 16384, 9600).count());
        CHECK_EQUAL(0, TimeToTransmit(0, 9600).count());
        CHECK_EQUAL(0, TimeToTransmit(32, 0).count());
    }
}
