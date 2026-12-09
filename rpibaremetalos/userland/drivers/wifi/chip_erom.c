// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Adapted from OpenBSD's bwfm.c (bwfm_chip_dmp_erom_scan, bwfm_chip_dmp_get_regaddr), which carries this notice:
//
//  Copyright (c) 2010-2016 Broadcom Corporation
//  Copyright (c) 2016,2017 Patrick Wildt <patrick@blueri.se>
//
//  Permission to use, copy, modify, and/or distribute this software for any
//  purpose with or without fee is hereby granted, provided that the above
//  copyright notice and this permission notice appear in all copies.
//
//  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
//  WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
//  MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
//  ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
//  WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
//  ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
//  OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//
//  Changed here: every read is checked and the walk is bounded, so a chip that returns garbage ends the scan instead
//      of looping; cores go into a caller's array.

#include "chip_erom.h"

#define DESCRIPTOR_MASK                 0x0000000Fu
#define DESCRIPTOR_COMPONENT            0x00000001u
#define DESCRIPTOR_MASTER_PORT          0x00000003u
#define DESCRIPTOR_ADDRESS              0x00000005u
#define DESCRIPTOR_ADDRESS_64           0x00000008u
#define DESCRIPTOR_END                  0x0000000Fu

#define COMPONENT_PART(value)           (((value) >> 8) & 0xFFF)
#define COMPONENT_REVISION(value)       (((value) >> 24) & 0xFF)
#define COMPONENT_SLAVE_WRAPPERS(value) (((value) >> 19) & 0x1F)
#define COMPONENT_MASTER_WRAPPERS(value) (((value) >> 14) & 0x1F)

#define SLAVE_ADDRESS(value)            ((value) & 0xFFFFF000u)
#define SLAVE_TYPE(value)               (((value) >> 6) & 0x3)
#define SLAVE_SIZE_TYPE(value)          (((value) >> 4) & 0x3)

#define SLAVE_TYPE_SLAVE                0
#define SLAVE_TYPE_SLAVE_WRAPPER        2
#define SLAVE_TYPE_MASTER_WRAPPER       3

#define SLAVE_SIZE_4K                   0
#define SLAVE_SIZE_8K                   1
#define SLAVE_SIZE_DESCRIPTOR           3

#define FAILED                          -1
#define NO_ADDRESS                      1

typedef struct Walk
{
    BackplaneReader read;
    void *context;
    uint32_t address;
    uint32_t words;
} Walk;

//  The next word, without moving past it.

static int Peek(Walk *walk, uint32_t *value)
{
    if (walk->words >= EROM_MAX_WORDS)
    {
        return FAILED;
    }

    return (walk->read(walk->context, walk->address, value) == 0) ? 0 : FAILED;
}

static void Advance(Walk *walk, uint32_t words)
{
    walk->address += 4 * words;
    walk->words += words;
}

static int Next(Walk *walk, uint32_t *value)
{
    if (Peek(walk, value) != 0)
    {
        return FAILED;
    }

    Advance(walk, 1);

    return 0;
}

//  A core's register and wrapper addresses, from the address descriptors after its component descriptors.
//      NO_ADDRESS when it has none; the walk is then at the next component or the end.

static int CoreAddresses(Walk *walk, uint32_t *base, uint32_t *wrapper)
{
    uint32_t value;
    uint32_t wrapper_type;

    *base = 0;
    *wrapper = 0;

    if (Peek(walk, &value) != 0)
    {
        return FAILED;
    }

    if ((value & DESCRIPTOR_MASK) == DESCRIPTOR_MASTER_PORT)
    {
        wrapper_type = SLAVE_TYPE_MASTER_WRAPPER;
        Advance(walk, 1);
    }
    else if (((value & DESCRIPTOR_MASK) & ~DESCRIPTOR_ADDRESS_64) == DESCRIPTOR_ADDRESS)
    {
        wrapper_type = SLAVE_TYPE_SLAVE_WRAPPER;
    }
    else
    {
        return NO_ADDRESS;
    }

    while ((*base == 0) || (*wrapper == 0))
    {
        uint32_t type;

        do
        {
            if (Peek(walk, &value) != 0)
            {
                return FAILED;
            }

            type = value & DESCRIPTOR_MASK;

            if (type == DESCRIPTOR_COMPONENT)
            {
                return 0;
            }

            if (type == DESCRIPTOR_END)
            {
                return NO_ADDRESS;
            }

            Advance(walk, 1);
        } while ((type & ~DESCRIPTOR_ADDRESS_64) != DESCRIPTOR_ADDRESS);

        if ((type & DESCRIPTOR_ADDRESS_64) != 0)
        {
            Advance(walk, 1);
        }

        const uint32_t size_type = SLAVE_SIZE_TYPE(value);

        if (size_type == SLAVE_SIZE_DESCRIPTOR)
        {
            uint32_t size;

            if (Peek(walk, &size) != 0)
            {
                return FAILED;
            }

            Advance(walk, ((size & DESCRIPTOR_ADDRESS_64) != 0) ? 2 : 1);
        }

        if ((size_type != SLAVE_SIZE_4K) && (size_type != SLAVE_SIZE_8K))
        {
            continue;
        }

        if ((*base == 0) && (SLAVE_TYPE(value) == SLAVE_TYPE_SLAVE))
        {
            *base = SLAVE_ADDRESS(value);
        }

        if ((*wrapper == 0) && (SLAVE_TYPE(value) == wrapper_type))
        {
            *wrapper = SLAVE_ADDRESS(value);
        }
    }

    return 0;
}

int ScanEnumerationRom(BackplaneReader read, void *context, uint32_t erom, ChipCore *cores, uint32_t capacity)
{
    Walk walk = {read, context, erom, 0};
    uint32_t count = 0;

    for (;;)
    {
        uint32_t value;

        if (Next(&walk, &value) != 0)
        {
            return FAILED;
        }

        const uint32_t type = value & DESCRIPTOR_MASK;

        if (type == DESCRIPTOR_END)
        {
            return (int)count;
        }

        if (type != DESCRIPTOR_COMPONENT)
        {
            continue;
        }

        const uint32_t part = COMPONENT_PART(value);

        if (Next(&walk, &value) != 0)
        {
            return FAILED;
        }

        if ((value & DESCRIPTOR_MASK) != DESCRIPTOR_COMPONENT)
        {
            return FAILED;
        }

        const uint32_t wrappers = COMPONENT_MASTER_WRAPPERS(value) + COMPONENT_SLAVE_WRAPPERS(value);
        const uint32_t revision = COMPONENT_REVISION(value);

        if ((wrappers == 0) && (part != CORE_PMU) && (part != CORE_GCI))
        {
            continue;
        }

        uint32_t base;
        uint32_t wrapper;
        const int found = CoreAddresses(&walk, &base, &wrapper);

        if (found == FAILED)
        {
            return FAILED;
        }

        if ((found == 0) && (count < capacity))
        {
            cores[count].id = part;
            cores[count].revision = revision;
            cores[count].base = base;
            cores[count].wrapper = wrapper;
            count++;
        }
    }
}
