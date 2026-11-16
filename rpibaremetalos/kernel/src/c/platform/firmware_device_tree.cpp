// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "platform/firmware_device_tree.h"

#include <string.h>

#include "heaps.h"
#include "platform/address_space_layout.h"
#include "platform/kernel_command_line.h"

extern "C" uint64_t __firmware_device_tree_address;

namespace
{
    FirmwareDeviceTreeCapture capture = {FirmwareDeviceTreeStatus::NOT_CAPTURED, 0, DeviceTree::OpenResult::TOO_SMALL};
    DeviceTree firmware_device_tree;

    bool InsideRAM(uint64_t physical_address, uint64_t size, uint64_t ram_size_in_bytes)
    {
        return (physical_address < ram_size_in_bytes) && (size <= ram_size_in_bytes - physical_address);
    }
} // namespace

void CaptureFirmwareDeviceTree(uint64_t ram_size_in_bytes)
{
    uint64_t physical_address = __firmware_device_tree_address;

    //  QEMU loads the supervisor's ELF over the slot its generic loader could fill, so a QEMU run names the address
    //      on the command line instead.  Only there: on hardware the firmware's word is the only source.

    if ((physical_address == 0) && (KernelCommandLine::Host() == HostType::QEMU))
    {
        KernelCommandLine::DeviceTreeAddress(physical_address);
    }

    capture.physical_address = physical_address;

    if (physical_address == 0)
    {
        capture.status = FirmwareDeviceTreeStatus::NOT_PASSED;
        return;
    }

    if (((physical_address % 8) != 0) || !InsideRAM(physical_address, DeviceTree::HEADER_SIZE, ram_size_in_bytes))
    {
        capture.status = FirmwareDeviceTreeStatus::OUTSIDE_RAM;
        return;
    }

    const uint8_t *original = reinterpret_cast<const uint8_t *>(PhysicalToKernelVirtualAddress(physical_address));

    if (DeviceTree::BigEndian32(original) != DeviceTree::MAGIC)
    {
        capture.status = FirmwareDeviceTreeStatus::REFUSED;
        capture.open_result = DeviceTree::OpenResult::BAD_MAGIC;
        return;
    }

    const uint32_t total_size = DeviceTree::BigEndian32(original + 4);

    if (total_size > MAX_FIRMWARE_DEVICE_TREE_SIZE)
    {
        capture.status = FirmwareDeviceTreeStatus::TOO_LARGE;
        return;
    }

    if (!InsideRAM(physical_address, total_size, ram_size_in_bytes))
    {
        capture.status = FirmwareDeviceTreeStatus::OUTSIDE_RAM;
        return;
    }

    void *copy = __os_static_heap_resource.allocate(total_size, 8);

    if (copy == nullptr)
    {
        capture.status = FirmwareDeviceTreeStatus::NO_MEMORY;
        return;
    }

    memcpy(copy, original, total_size);

    capture.open_result = firmware_device_tree.Open(copy, total_size);
    capture.status = (capture.open_result == DeviceTree::OpenResult::SUCCESS) ? FirmwareDeviceTreeStatus::CAPTURED
                                                                              : FirmwareDeviceTreeStatus::REFUSED;
}

const FirmwareDeviceTreeCapture &GetFirmwareDeviceTreeCapture()
{
    return capture;
}

const DeviceTree &GetFirmwareDeviceTree()
{
    return firmware_device_tree;
}

const char *ToString(FirmwareDeviceTreeStatus status)
{
    switch (status)
    {
    case FirmwareDeviceTreeStatus::NOT_CAPTURED:
        return "not captured";
    case FirmwareDeviceTreeStatus::NOT_PASSED:
        return "none passed by the firmware";
    case FirmwareDeviceTreeStatus::OUTSIDE_RAM:
        return "outside RAM or misaligned";
    case FirmwareDeviceTreeStatus::TOO_LARGE:
        return "too large";
    case FirmwareDeviceTreeStatus::REFUSED:
        return "refused";
    case FirmwareDeviceTreeStatus::NO_MEMORY:
        return "no memory for the copy";
    case FirmwareDeviceTreeStatus::CAPTURED:
        return "captured";
    }

    return "unknown";
}

const char *ToString(DeviceTree::OpenResult result)
{
    switch (result)
    {
    case DeviceTree::OpenResult::SUCCESS:
        return "success";
    case DeviceTree::OpenResult::TOO_SMALL:
        return "too small";
    case DeviceTree::OpenResult::BAD_MAGIC:
        return "bad magic";
    case DeviceTree::OpenResult::BAD_VERSION:
        return "unsupported version";
    case DeviceTree::OpenResult::BAD_TOTAL_SIZE:
        return "bad total size";
    case DeviceTree::OpenResult::BAD_BLOCKS:
        return "blocks outside the blob";
    case DeviceTree::OpenResult::BAD_STRUCTURE:
        return "malformed structure";
    }

    return "unknown";
}
