// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The shared SDHCI host's clock arithmetic is pure in the user tree; it compiles here as it is.

#include "../../userland/drivers/lib/sdhci_clock.cpp"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(SdhciClockTests)
    {};
#pragma GCC diagnostic pop

    uint32_t ClockFor(uint32_t base_hz, uint32_t target_hz, bool any_divider = false)
    {
        return SdhciClock(base_hz, any_divider).Hz(target_hz);
    }

    uint32_t FieldFor(uint32_t base_hz, uint32_t target_hz, bool any_divider = false)
    {
        return SdhciClock(base_hz, any_divider).DividerField(target_hz);
    }

    uint32_t Divider(uint32_t base_hz, uint32_t target_hz, bool any_divider)
    {
        return SdhciClock::Divider(base_hz, target_hz, any_divider);
    }

    TEST(SdhciClockTests, TargetsReachableByAPowerOfTwoAreMetExactly)
    {
        CHECK_EQUAL(25000000u, ClockFor(200000000, 25000000));
        CHECK_EQUAL(25000000u, ClockFor(100000000, 25000000));
        CHECK_EQUAL(50000000u, ClockFor(200000000, 50000000));
        CHECK_EQUAL(4u, Divider(200000000, 25000000, false));
    }

    TEST(SdhciClockTests, TheClockNeverExceedsTheTarget)
    {
        const uint32_t bases[] = {54000000, 100000000, 200000000, 250000000};
        const uint32_t targets[] = {400000, 6000000, 25000000, 33000000, 50000000};
        const bool any_dividers[] = {false, true};

        for (uint32_t base : bases)
        {
            for (uint32_t target : targets)
            {
                for (bool any_divider : any_dividers)
                {
                    const uint32_t clock = ClockFor(base, target, any_divider);

                    CHECK(clock <= target);
                    CHECK(clock * 2 > target);  //  and is within a factor of two of it
                }
            }
        }
    }

    TEST(SdhciClockTests, ABaseNoFasterThanTheTargetIsUndivided)
    {
        CHECK_EQUAL(0u, Divider(50000000, 50000000, false));
        CHECK_EQUAL(0u, Divider(10000000, 25000000, false));
        CHECK_EQUAL(50000000u, ClockFor(50000000, 50000000));
        CHECK_EQUAL(10000000u, ClockFor(10000000, 25000000));
        CHECK_EQUAL(0x0000u, FieldFor(50000000, 50000000));

        //  Just faster than the target: halved.

        CHECK_EQUAL(1u, Divider(54000000, 50000000, false));
        CHECK_EQUAL(27000000u, ClockFor(54000000, 50000000));
    }

    TEST(SdhciClockTests, TheDividerIsAPowerOfTwoBetweenOneAnd512)
    {
        CHECK_EQUAL(1u, Divider(50000000, 25000000, false));
        CHECK_EQUAL(256u, Divider(200000000, 400000, false));
        CHECK_EQUAL(512u, Divider(250000000, 100000, false));   //  slower than the divider reaches: clamped
        CHECK_EQUAL(512u, Divider(200000000, 0, false));

        for (uint32_t target = 100000; target <= 50000000; target += 99991)
        {
            const uint32_t divider = Divider(200000000, target, false);

            CHECK_EQUAL(0u, divider & (divider - 1));
        }
    }

    TEST(SdhciClockTests, AnSdhci3HostTakesTheSmallestDividerOfAny)
    {
        //  The Pi 4's legacy controller: 250 MHz.  50 MHz needs 2.5, so 3; 25 MHz is exact at 5.

        CHECK_EQUAL(3u, Divider(250000000, 50000000, true));
        CHECK_EQUAL(41666666u, ClockFor(250000000, 50000000, true));
        CHECK_EQUAL(5u, Divider(250000000, 25000000, true));
        CHECK_EQUAL(25000000u, ClockFor(250000000, 25000000, true));
        CHECK_EQUAL(313u, Divider(250000000, 400000, true));
        CHECK_EQUAL(1023u, Divider(250000000, 100000, true));     //  slower than the divider reaches: clamped
        CHECK_EQUAL(0u, Divider(50000000, 50000000, true));

        //  Never slower than the power of two the SDHCI 2.0 rule would give, from the setup clock up.

        for (uint32_t target = 400000; target <= 50000000; target += 99991)
        {
            CHECK(ClockFor(250000000, target, true) >= ClockFor(250000000, target, false));
        }

        CHECK_EQUAL(0x0300u, FieldFor(250000000, 50000000, true));       //  3 in bits 15-8
        CHECK_EQUAL(0x3940u, FieldFor(250000000, 400000, true));          //  313: 0x39 in bits 15-8, bit 8 at bit 6
    }

    TEST(SdhciClockTests, TheFieldSplitsTheDividerAcrossControl1)
    {
        CHECK_EQUAL(0x0400u, FieldFor(200000000, 25000000));  //  4 in bits 15-8
        CHECK_EQUAL(0x0100u, FieldFor(50000000, 25000000));
        CHECK_EQUAL(0x0040u, FieldFor(200000000, 400000));    //  256: bit 8 of the divider at bit 6
        CHECK_EQUAL(0x0080u, FieldFor(250000000, 100000));    //  512: bit 9 at bit 7
    }
}
