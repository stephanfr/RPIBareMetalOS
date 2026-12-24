// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The kernel's side of the USB host driver, which runs at EL0 over the usb channel (uapi/usb.h).  A call made while
//      no driver serves fails; a call that times out restarts the driver.  The channel's data area is the controller's
//      DMA window, so the kernel cleans and invalidates it around every call.

#include <stdint.h>

#include "uapi/usb.h"

//  The devices the driver has enumerated, up to 'capacity'.  Returns the count, or a negative CHANNEL_* result.

int UsbList(UsbDeviceRecord *devices, uint32_t capacity);

//  A mass-storage request's outcome: channel_result_ is a CHANNEL_* result, and reply_ is the driver's only when it is
//      CHANNEL_SUCCESS.  reply_.result is then a USB_* result, and its counts are bounded by what was asked.

struct UsbBlockCall
{
    int channel_result_;
    UsbBlockReply reply_;
};

//  The capacity of the mass-storage device at 'address'.

UsbBlockCall UsbCapacity(uint32_t address);

//  'blocks' blocks from 'lba' into 'buffer', which takes 'capacity' bytes: at most USB_DATA_BLOCKS_SIZE a call.

UsbBlockCall UsbReadBlocks(uint32_t address, uint32_t lba, uint32_t blocks, uint8_t *buffer, uint32_t capacity);

//  'length' bytes from 'data' to the blocks from 'lba': 'blocks' of the device's block size.

UsbBlockCall UsbWriteBlocks(uint32_t address, uint32_t lba, uint32_t blocks, const uint8_t *data, uint32_t length);
