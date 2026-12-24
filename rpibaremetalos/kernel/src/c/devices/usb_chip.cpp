// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/usb_chip.h"

#include "asm_utility.h"
#include "devices/log.h"
#include "devices/user_device_registry.h"
#include "platform/address_space_layout.h"
#include "platform/gpu_mailbox_messages.h"
#include "platform/hypervisor.h"
#include "platform/mmu_manager.h"
#include "platform/platform_info.h"
#include "task/channels.h"
#include "task/tasks.h"
#include "uapi/usb.h"

namespace
{
    constexpr uint32_t USB_POWER_OFF_MS = 10;
    constexpr uint32_t USB_POWER_ON_MS = 10;

    //  The firmware's power state: bit 0 on, bit 1 wait until stable.

    constexpr uint32_t USB_POWER_ON = 3;

    bool SetUsbPower(uint32_t state)
    {
        GPUMailbox mailbox(GetPlatformInfo().GetMailboxRegisterBase());
        SetBoardPowerStateTag tag(MailboxPowerDeviceIdentifiers::USB_HCD, state);
        GPUMailboxPropertyMessage message(tag);

        return mailbox.sendMessage(message);
    }
} // namespace

bool UsbPresent()
{
    UserDeviceDescriptor descriptor;

    return FindUserDevice(GetPlatformInfo().GetBoardType(), UserDeviceId::USB, descriptor);
}

void CycleUsbPower()
{
    using minstd::chrono::milliseconds;

    const uint64_t data_physical = ChannelDataPhysical(ChannelId::USB);

    if (data_physical == 0)
    {
        LogError("USB: the usb channel has no data area\n");
        return;
    }

    //  The kernel zeroed the data area through its cacheable view; a dirty line written back later would overwrite
    //      what the controller has put there.

    CleanAndInvalidateToPointOfCoherency(PhysicalToKernelVirtualAddress(data_physical), USB_DATA_SIZE);

    if (Hypervisor::UsbWindow(0, 0) != HVC_SUCCESS)
    {
        LogError("USB: the DMA window could not be cleared\n");
    }

    if (!SetUsbPower(0))
    {
        LogError("USB: the controller could not be powered off\n");
    }

    task::Task::GetTask().SleepFor(milliseconds(USB_POWER_OFF_MS));

    if (!SetUsbPower(USB_POWER_ON))
    {
        LogError("USB: the controller could not be powered on\n");
    }

    task::Task::GetTask().SleepFor(milliseconds(USB_POWER_ON_MS));

    if (Hypervisor::UsbWindow(data_physical, USB_DATA_SIZE) != HVC_SUCCESS)
    {
        LogError("USB: the DMA window could not be set\n");
    }
}

unsigned long UsbDriverArgument()
{
    const uint64_t data_physical = ChannelDataPhysical(ChannelId::USB);

    if (data_physical == 0)
    {
        return 0;
    }

    const void *bus_address = MMUManager::Instance().ARMToGPUAddress(reinterpret_cast<void *>(PhysicalToKernelVirtualAddress(data_physical)));

    return USB_ARGUMENT(reinterpret_cast<uint64_t>(bus_address));
}
