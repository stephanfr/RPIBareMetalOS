// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The SDHOST command translation is pure in the user tree; it compiles here as it is.

#include "../../userland/drivers/lib/sdhost_command.cpp"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(SdhostCommandTests)
    {};
#pragma GCC diagnostic pop

    TEST(SdhostCommandTests, TheIndexIsTheCommandsAndNewIsAlwaysSet)
    {
        CHECK_EQUAL(SDCMD_NEW | SDCMD_NO_RESPONSE, SdhostCommandFor(CMD_INDEX(0)));
        CHECK_EQUAL(SDCMD_NEW | SDCMD_NO_RESPONSE | 3, SdhostCommandFor(CMD_INDEX(3)));
        CHECK_EQUAL(SDCMD_NEW | SDCMD_NO_RESPONSE | 41, SdhostCommandFor(CMD_INDEX(41)));
        CHECK_EQUAL(SDCMD_NEW | SDCMD_NO_RESPONSE | 63, SdhostCommandFor(CMD_INDEX(63)));
    }

    TEST(SdhostCommandTests, TheResponseSelectsItsSdcmdBits)
    {
        CHECK_EQUAL(SDCMD_NEW | SDCMD_LONG_RESPONSE | 2,
                    SdhostCommandFor(CMD_INDEX(2) | CMD_RESPONSE_136 | CMD_CRC));
        CHECK_EQUAL(SDCMD_NEW | SDCMD_BUSYWAIT | 7,
                    SdhostCommandFor(CMD_INDEX(7) | CMD_RESPONSE_48_BUSY | CMD_CRC));
        CHECK_EQUAL(SDCMD_NEW | SDCMD_BUSYWAIT | 12,
                    SdhostCommandFor(CMD_INDEX(12) | CMD_RESPONSE_48_BUSY | CMD_CRC | CMD_ABORT));
    }

    TEST(SdhostCommandTests, ADataCommandCarriesItsDirection)
    {
        CHECK_EQUAL(SDCMD_NEW | SDCMD_READ | 17,
                    SdhostCommandFor(CMD_INDEX(17) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA | CMD_READ));
        CHECK_EQUAL(SDCMD_NEW | SDCMD_WRITE | 24,
                    SdhostCommandFor(CMD_INDEX(24) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA));
        CHECK_EQUAL(SDCMD_NEW | SDCMD_LONG_RESPONSE | SDCMD_READ | 51,
                    SdhostCommandFor(CMD_INDEX(51) | CMD_RESPONSE_136 | CMD_DATA | CMD_READ));
    }

    TEST(SdhostCommandTests, TheDividerGivesThePlanRatesAt400Mhz)
    {
        CHECK_EQUAL(998, SdhostDivider(400000000, 400000));
        CHECK_EQUAL(14, SdhostDivider(400000000, 25000000));
        CHECK_EQUAL(6, SdhostDivider(400000000, 50000000));
    }

    TEST(SdhostCommandTests, TheDividerNeverExceedsTheTargetAndIsCapped)
    {
        CHECK_EQUAL(0, SdhostDivider(400000000, 400000000));
        CHECK_EQUAL(0, SdhostDivider(400000000, 500000000));
        CHECK_EQUAL(0x7FF, SdhostDivider(4000000000u, 400000));
    }
}