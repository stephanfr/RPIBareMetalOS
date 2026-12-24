// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The firmware's board revision code.  A new-style code sets bit 23 and carries the board type in bits 11:4; an
//      old-style code (the first Pi 1 and Pi 2 boards) has no type field.

constexpr uint32_t BOARD_REVISION_NEW_STYLE = 1u << 23;
constexpr uint32_t BOARD_REVISION_TYPE_SHIFT = 4;
constexpr uint32_t BOARD_REVISION_TYPE_MASK = 0xFF;
constexpr uint32_t BOARD_TYPE_RPI3B_PLUS = 0x0D;

//  The Pi 3B+, the only Pi 3 with the BCM43455 WiFi chip this OS drives.

constexpr bool IsRPI3BPlusRevision(uint32_t revision)
{
    return ((revision & BOARD_REVISION_NEW_STYLE) != 0) &&
           (((revision >> BOARD_REVISION_TYPE_SHIFT) & BOARD_REVISION_TYPE_MASK) == BOARD_TYPE_RPI3B_PLUS);
}
