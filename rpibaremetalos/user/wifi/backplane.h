// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The chip's backplane through SDIO function 1: a 32 KB window whose base is set through three function 1
//      registers, and the ALP clock the backplane needs before it answers.

#include <stdint.h>

#include "sdio.h"

typedef struct Backplane
{
    Sdio *sdio;
    uint32_t window;
    int window_set;
} Backplane;

void BackplaneInitialize(Backplane *backplane, Sdio *sdio);

//  Function 1 registers (0x10000-0x1FFFF), one byte at a time.

int BackplaneReadRegister(Backplane *backplane, uint32_t address, uint8_t *value);
int BackplaneWriteRegister(Backplane *backplane, uint32_t address, uint8_t value);

int BackplaneRead32(Backplane *backplane, uint32_t address, uint32_t *value);
int BackplaneWrite32(Backplane *backplane, uint32_t address, uint32_t value);

//  Points the window at the 32 KB that hold 'address'.

int BackplaneSelectWindow(Backplane *backplane, uint32_t address);

//  'length' bytes, a multiple of 4, of the chip's memory at 'address', in pieces that each stay inside one window.

int BackplaneReadMemory(Backplane *backplane, uint32_t address, uint32_t *buffer, uint32_t length);
int BackplaneWriteMemory(Backplane *backplane, uint32_t address, const uint32_t *buffer, uint32_t length);

//  Requests the ALP clock and waits for it, then forces it on.

int BackplaneRequestAlp(Backplane *backplane);

//  For ScanEnumerationRom(): 'context' is the Backplane.

int BackplaneReader32(void *context, uint32_t address, uint32_t *value);
