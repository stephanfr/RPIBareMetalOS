// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include "platform/device_tree.h"

//  The device tree the firmware passed at boot.  InitializePlatform copies it into the static heap, before the
//      memory manager can hand its pages out and before stage-2 can unmap them; the copy never changes after that.
//      A board booted without one, or with one that fails DeviceTree::Open, has an invalid tree, and boots anyway.

typedef enum class FirmwareDeviceTreeStatus : uint32_t
{
    NOT_CAPTURED = 0,
    NOT_PASSED,  //  x0 was 0 (and, under QEMU, no devicetree= on the command line)
    OUTSIDE_RAM, //  the address, or the blob's size, runs past ARM RAM, or isn't 8-byte aligned
    TOO_LARGE,   //  totalsize over MAX_FIRMWARE_DEVICE_TREE_SIZE
    REFUSED,     //  DeviceTree::Open refused it; see open_result
    NO_MEMORY,
    CAPTURED,
} FirmwareDeviceTreeStatus;

constexpr uint32_t MAX_FIRMWARE_DEVICE_TREE_SIZE = 256 * 1024;

struct FirmwareDeviceTreeCapture
{
    FirmwareDeviceTreeStatus status;
    uint64_t physical_address;
    DeviceTree::OpenResult open_result;
};

void CaptureFirmwareDeviceTree(uint64_t ram_size_in_bytes);

const FirmwareDeviceTreeCapture &GetFirmwareDeviceTreeCapture();
const DeviceTree &GetFirmwareDeviceTree();

const char *ToString(FirmwareDeviceTreeStatus status);
const char *ToString(DeviceTree::OpenResult result);
