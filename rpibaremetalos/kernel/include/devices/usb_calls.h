// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What a client can ask of the USB host driver over the usb channel (uapi/usb.h).  Plain code, compiled into the
//      kernel, for its tests, and into the command line, over the AskUsb() that each has of its own.

#include <stddef.h>
#include <stdint.h>

#include <bytes>
#include <optional>

#include "uapi/usb.h"

struct UsbCall
{
    minstd::byte_view request_;
    minstd::byte_region reply_;
    minstd::byte_view data_ = {};           //  to the driver
    minstd::byte_region received_ = {};     //  from the driver
};

struct UsbAnswer
{
    int channel_result_ = CHANNEL_NO_SERVER;    //  CHANNEL_SUCCESS only if the driver filled the reply
    size_t received_ = 0;
};

//  A call that times out has the driver restarted.

UsbAnswer AskUsb(const UsbCall &call);

//  The devices the driver has enumerated.  reply_ is the driver's only if channel_result_ is CHANNEL_SUCCESS; its count
//      is then at most USB_MAX_DEVICES.

struct UsbListCall
{
    int channel_result_ = CHANNEL_NO_SERVER;
    UsbListReply reply_ = {};

    bool Succeeded() const
    {
        return (channel_result_ == CHANNEL_SUCCESS) && (reply_.result == USB_SUCCESS);
    }
};

UsbListCall UsbList();

//  The address of the first mass-storage device listed.

minstd::optional<uint32_t> FindUsbStorage(const UsbListReply &devices);

//  The outcome of a request to a mass-storage device.  As above; its blocks are at most those asked for.

struct UsbBlockCall
{
    int channel_result_ = CHANNEL_NO_SERVER;
    UsbBlockReply reply_ = {};

    bool Succeeded() const
    {
        return (channel_result_ == CHANNEL_SUCCESS) && (reply_.result == USB_SUCCESS);
    }
};

UsbBlockCall UsbCapacity(uint32_t address);

//  'blocks' blocks from 'lba', into 'data', which must take them all: at most USB_DATA_SIZE bytes a call.

UsbBlockCall UsbReadBlocks(uint32_t address, uint32_t lba, uint32_t blocks, minstd::byte_region data);

//  'data' is 'blocks' blocks of the device's size.

UsbBlockCall UsbWriteBlocks(uint32_t address, uint32_t lba, uint32_t blocks, minstd::byte_view data);
