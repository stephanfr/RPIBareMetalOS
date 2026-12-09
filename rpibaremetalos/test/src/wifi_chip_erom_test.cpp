// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The WiFi driver's enumeration ROM scan is pure C in the user tree; it compiles here as it is.

#include "../../userland/drivers/wifi/chip_erom.c"

namespace
{
    constexpr uint32_t EROM = 0x18010000;
    constexpr uint32_t MAX_WORDS = 64;
    constexpr uint32_t CAPACITY = 16;

    constexpr uint32_t COMPONENT = 0x1;
    constexpr uint32_t MASTER_PORT = 0x3;
    constexpr uint32_t ADDRESS = 0x5;
    constexpr uint32_t ADDRESS_64 = 0x8;
    constexpr uint32_t END = 0xF;

    constexpr uint32_t SLAVE = 0;
    constexpr uint32_t SLAVE_WRAPPER = 2;
    constexpr uint32_t MASTER_WRAPPER = 3;

    constexpr uint32_t SIZE_4K = 0;
    constexpr uint32_t SIZE_16K = 2;
    constexpr uint32_t SIZE_DESCRIPTOR = 3;

    //  A ROM built word by word, read as the chip would serve it.  Past its words it reads as empty descriptors.

    struct Rom
    {
        uint32_t words[MAX_WORDS] = {};
        uint32_t count = 0;
        uint32_t fail_at = ~0U;

        Rom &Add(uint32_t word)
        {
            words[count++] = word;
            return *this;
        }

        Rom &Core(uint32_t part, uint32_t revision, uint32_t master_wrappers, uint32_t slave_wrappers)
        {
            Add((0x4BFU << 20) | (part << 8) | COMPONENT);
            return Add((revision << 24) | (slave_wrappers << 19) | (master_wrappers << 14) | COMPONENT);
        }

        Rom &Address(uint32_t base, uint32_t type, uint32_t size_type = SIZE_4K, uint32_t flags = 0)
        {
            return Add(base | (type << 6) | (size_type << 4) | ADDRESS | flags);
        }

        static int Read(void *context, uint32_t address, uint32_t *value)
        {
            Rom &rom = *static_cast<Rom *>(context);
            const uint32_t index = (address - EROM) / 4;

            if (address == rom.fail_at)
            {
                return 1;
            }

            *value = (index < MAX_WORDS) ? rom.words[index] : 0;

            return 0;
        }
    };

    //  The shape of a CYW43455's ROM, cut down: chipcommon, the 802.11 MAC and the CR4 behind master ports, a
    //      component with no wrappers, and the PMU, which has none but is kept.

    Rom TypicalRom()
    {
        Rom rom;

        rom.Core(CORE_CHIPCOMMON, 43, 1, 0).Add(MASTER_PORT).Address(0x18000000, SLAVE).Address(0x18100000, MASTER_WRAPPER);
        rom.Core(CORE_80211, 42, 1, 0).Add(MASTER_PORT).Address(0x18001000, SLAVE).Address(0x18101000, MASTER_WRAPPER);
        rom.Core(0x367, 0, 0, 0);
        rom.Core(CORE_PMU, 26, 0, 0).Address(0x18012000, SLAVE);
        rom.Core(CORE_ARM_CR4, 7, 1, 0).Add(MASTER_PORT).Address(0x18002000, SLAVE).Address(0x18102000, MASTER_WRAPPER);
        rom.Add(END);

        return rom;
    }

    void CheckCore(const ChipCore &core, uint32_t id, uint32_t revision, uint32_t base, uint32_t wrapper)
    {
        CHECK_EQUAL(id, core.id);
        CHECK_EQUAL(revision, core.revision);
        CHECK_EQUAL(base, core.base);
        CHECK_EQUAL(wrapper, core.wrapper);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChipEromScanTests)
    {
        ChipCore cores[CAPACITY] = {};
    };

    TEST_GROUP(ChipEromHostileTests)
    {
        ChipCore cores[CAPACITY] = {};
    };
#pragma GCC diagnostic pop

    TEST(ChipEromScanTests, ReadsEachCoreWithItsAddressesInRomOrder)
    {
        Rom rom = TypicalRom();

        CHECK_EQUAL(4, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, CAPACITY));

        CheckCore(cores[0], CORE_CHIPCOMMON, 43, 0x18000000, 0x18100000);
        CheckCore(cores[1], CORE_80211, 42, 0x18001000, 0x18101000);
        CheckCore(cores[2], CORE_PMU, 26, 0x18012000, 0);
        CheckCore(cores[3], CORE_ARM_CR4, 7, 0x18002000, 0x18102000);
    }

    //  As in OpenBSD: a core still missing a wrapper when the ROM ends is left out.

    TEST(ChipEromScanTests, ACoreCutOffByTheEndIsLeftOut)
    {
        Rom rom;

        rom.Core(CORE_CHIPCOMMON, 43, 1, 0).Add(MASTER_PORT).Address(0x18000000, SLAVE).Address(0x18100000, MASTER_WRAPPER);
        rom.Core(CORE_PMU, 26, 0, 0).Address(0x18012000, SLAVE).Add(END);

        CHECK_EQUAL(1, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, CAPACITY));
    }

    TEST(ChipEromScanTests, SlaveWrappersServeCoresWithoutAMasterPort)
    {
        Rom rom;

        rom.Core(CORE_SDIO_DEVICE, 21, 0, 1).Address(0x18004000, SLAVE).Address(0x18104000, SLAVE_WRAPPER).Add(END);

        CHECK_EQUAL(1, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, CAPACITY));
        CheckCore(cores[0], CORE_SDIO_DEVICE, 21, 0x18004000, 0x18104000);
    }

    TEST(ChipEromScanTests, SkipsRegionsThatAreNotPagesAndTheirWideForms)
    {
        Rom rom;

        rom.Core(CORE_SYSTEM_MEMORY, 3, 1, 0).Add(MASTER_PORT);
        rom.Address(0x00000000, SLAVE, SIZE_16K);                           //  a 16 KB region: not the registers
        rom.Address(0x00100000, SLAVE, SIZE_DESCRIPTOR).Add(0x00080000);    //  sized by the next word
        rom.Address(0x00200000, SLAVE, SIZE_DESCRIPTOR, ADDRESS_64).Add(0).Add(0x00040000 | ADDRESS_64).Add(0);
        rom.Address(0x18003000, SLAVE).Address(0x18103000, MASTER_WRAPPER).Add(END);

        CHECK_EQUAL(1, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, CAPACITY));
        CheckCore(cores[0], CORE_SYSTEM_MEMORY, 3, 0x18003000, 0x18103000);
    }

    TEST(ChipEromScanTests, StopsFillingAtCapacityButReadsToTheEnd)
    {
        Rom rom = TypicalRom();

        CHECK_EQUAL(2, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, 2));
        CHECK_EQUAL(CORE_80211, cores[1].id);
        CHECK_EQUAL(0U, cores[2].id);
    }

    TEST(ChipEromHostileTests, AFailedReadFailsTheScan)
    {
        Rom rom = TypicalRom();

        for (uint32_t word = 0; word < rom.count; word++)
        {
            rom.fail_at = EROM + 4 * word;
            CHECK_EQUAL(-1, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, CAPACITY));
        }
    }

    TEST(ChipEromHostileTests, ARomWithNoEndFails)
    {
        Rom rom;

        rom.Core(CORE_CHIPCOMMON, 1, 1, 0).Add(MASTER_PORT).Address(0x18000000, SLAVE);

        CHECK_EQUAL(-1, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, CAPACITY));
    }

    TEST(ChipEromHostileTests, AComponentCutShortFails)
    {
        Rom rom;

        rom.Add((CORE_CHIPCOMMON << 8) | COMPONENT).Add(ADDRESS).Add(END);

        CHECK_EQUAL(-1, ScanEnumerationRom(Rom::Read, &rom, EROM, cores, CAPACITY));
    }

    //  Garbage from a chip that isn't answering properly: the scan always ends, and never writes past capacity.

    TEST(ChipEromHostileTests, RandomRomsEndWithinBounds)
    {
        uint64_t state = 0x2545F4914F6CDD1DULL;
        ChipCore guarded[CAPACITY + 1];

        for (uint32_t round = 0; round < 5000; round++)
        {
            Rom rom;

            for (uint32_t i = 0; i < MAX_WORDS; i++)
            {
                state ^= state << 13;
                state ^= state >> 7;
                state ^= state << 17;

                //  Mostly descriptor types the scan acts on, so it walks deep.

                const uint32_t types[] = {COMPONENT, MASTER_PORT, ADDRESS, ADDRESS | ADDRESS_64, END, 0};

                rom.Add((static_cast<uint32_t>(state >> 16) & ~0xFU) | types[(state >> 4) % 6]);
            }

            const uint32_t capacity = static_cast<uint32_t>(state % (CAPACITY + 1));

            guarded[capacity].id = 0xDEAD;

            const int count = ScanEnumerationRom(Rom::Read, &rom, EROM, guarded, capacity);

            CHECK(count >= -1);
            CHECK(count <= static_cast<int>(capacity));
            CHECK_EQUAL(0xDEADU, guarded[capacity].id);
        }
    }
} // namespace
