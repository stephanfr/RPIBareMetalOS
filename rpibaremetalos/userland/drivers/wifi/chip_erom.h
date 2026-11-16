// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The chip's backplane: its ID register, and the enumeration ROM that lists its cores.  Pure C over a read callback,
//      so the host tests run it against a synthetic ROM.

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define CHIP_BASE                       0x18000000u
#define CHIP_ID_REGISTER                0x00
#define CHIP_EROM_POINTER               0xFC

#define CHIP_ID(value)                  ((value) & 0xFFFF)
#define CHIP_REVISION(value)            (((value) >> 16) & 0xF)
#define CHIP_INTERCONNECT(value)        (((value) >> 28) & 0xF)
#define CHIP_INTERCONNECT_AI            1

#define CORE_CHIPCOMMON                 0x800
#define CORE_INTERNAL_MEMORY            0x80E
#define CORE_80211                      0x812
#define CORE_PMU                        0x827
#define CORE_SDIO_DEVICE                0x829
#define CORE_ARM_CM3                    0x82A
#define CORE_ARM_CR4                    0x83E
#define CORE_GCI                        0x840
#define CORE_SYSTEM_MEMORY              0x849

//  How far a scan reads before it gives up on a ROM with no end.

#define EROM_MAX_WORDS                  1024

typedef struct ChipCore
{
    uint32_t id;
    uint32_t revision;
    uint32_t base;
    uint32_t wrapper;
} ChipCore;

//  0 with the word at 'address' in *value; non-zero if the read failed.

typedef int (*BackplaneReader)(void *context, uint32_t address, uint32_t *value);

//  The cores in the ROM at 'erom', up to 'capacity' of them, in ROM order; -1 if a read failed or the ROM ran past
//      EROM_MAX_WORDS.

int ScanEnumerationRom(BackplaneReader read, void *context, uint32_t erom, ChipCore *cores, uint32_t capacity);

#ifdef __cplusplus
}
#endif
