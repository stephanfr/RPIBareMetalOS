// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Loading the firmware: the chip held passive while its image is written into RAM and read back, then the NVRAM at
//      the top of RAM, then the CR4 released and the chip's clocks and function 2 brought up for the firmware's frames.
//      Adapted from OpenBSD's if_bwfm_sdio.c (firmware.cpp carries its notice).

#include <stdint.h>

#include "chip.h"
#include "sdio.h"

#define FIRMWARE_OK                     0
#define FIRMWARE_BUS_FAILED             -1
#define FIRMWARE_VERIFY_FAILED          -2      /* RAM read back differently */
#define FIRMWARE_TOO_LARGE              -3      /* past the RAM, or into the NVRAM's space */
#define FIRMWARE_NO_HT_CLOCK            -4      /* the started firmware never brought up its clock */
#define FIRMWARE_NO_FUNCTION_2          -5      /* nor became ready for frames */

//  After ChipAttach(): halts the CR4, then sets the bus up as OpenBSD's attach does -- the SDIO core kept awake, the
//      WLAN reset, the PMU's resources reloaded, function 2 off -- and drops the clock request.

int FirmwarePrepare(Chip *chip, Sdio *sdio);

//  'length' bytes (a multiple of 4) of the image at 'offset', written and read back; *mismatch is the offset of the
//      first word that read back differently.  'reserved' bytes at the top of RAM stay free for the NVRAM.

int FirmwareWrite(Chip *chip, uint32_t offset, const uint32_t *data, uint32_t length, uint32_t reserved, uint32_t *mismatch);

//  Writes the condensed NVRAM to the top of RAM, starts the CR4 at 'reset_vector', and waits for the HT clock and for
//      function 2.  *save_restore says whether the chip keeps its clock forced from here on.

int FirmwareBoot(Chip *chip, Sdio *sdio, const uint8_t *nvram, uint32_t nvram_length, uint32_t reset_vector, int *save_restore);
