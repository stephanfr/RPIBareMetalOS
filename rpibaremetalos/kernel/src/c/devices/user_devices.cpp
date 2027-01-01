// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/user_devices.h"

#include <string.h>

#include <atomic>

#include "asm_utility.h"
#include "devices/log.h"
#include "devices/user_device_registry.h"
#include "devices/video/screen.h"
#include "platform/address_space_layout.h"
#include "platform/exception_manager.h"
#include "platform/hypervisor.h"
#include "platform/memory_model.h"
#include "platform/platform_info.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/task_impl.h"
#include "task/user_access.h"
#include "uapi/user_devices.h"

namespace
{
    constexpr uint32_t NO_OWNER = 0;            //  process ids start at 1
    constexpr uint32_t NO_ROUTE = 0;            //  route_ holds a ChannelId plus one

    //  One per UserDeviceId.  The ISR masks the line and wakes the owner; the owner unmasks it with an ack.

    class UserDevice : public InterruptServiceRoutine
    {
    public:
        UserDevice() = default;

        void SetDescriptor(const UserDeviceDescriptor &descriptor)
        {
            descriptor_ = descriptor;
            present_ = true;
        }

        bool Present() const
        {
            return present_;
        }

        const UserDeviceDescriptor &Descriptor() const
        {
            return descriptor_;
        }

        //  The DMA memory's physical address, or 0.

        uint64_t DmaMemory() const
        {
            return dma_memory_;
        }

        void SetDmaMemory(uint64_t physical)
        {
            dma_memory_ = physical;
        }

        bool HasInterrupt() const
        {
            return descriptor_.interrupt != Interrupts::NO_SUCH_INTERRUPT;
        }

        uint32_t Owner() const
        {
            return owner_.load(minstd::memory_order_acquire);
        }

        bool OwnedBy(uint32_t process_id) const
        {
            return Owner() == process_id;
        }

        //  False if another process owns it; true, too, if 'process_id' already does.

        bool Claim(uint32_t process_id)
        {
            uint32_t expected = NO_OWNER;

            return owner_.compare_exchange_strong(expected, process_id, minstd::memory_order_acq_rel) || (expected == process_id);
        }

        bool Reassign(uint32_t from, uint32_t to)
        {
            return owner_.compare_exchange_strong(from, to, minstd::memory_order_acq_rel);
        }

        void ClearRoute()
        {
            route_.store(NO_ROUTE, minstd::memory_order_release);
        }

        void Release(uint32_t process_id)
        {
            ClearRoute();

            uint32_t expected = process_id;

            owner_.compare_exchange_strong(expected, NO_OWNER, minstd::memory_order_acq_rel);
        }

        void RouteTo(ChannelId channel)
        {
            route_.store(static_cast<uint32_t>(channel) + 1, minstd::memory_order_release);
        }

        void MaskInterrupt()
        {
            GetExceptionManager().DisableInterrupt(descriptor_.interrupt, CoreList(CoreList::CoreID::CORE0));
        }

        void UnmaskInterrupt()
        {
            GetExceptionManager().EnableInterrupt(descriptor_.interrupt, CoreList(CoreList::CoreID::CORE0));
        }

        task::IODoorbell &Doorbell()
        {
            return doorbell_;
        }

        Interrupts InterruptType() const noexcept override
        {
            return descriptor_.interrupt;
        }

        InterruptServiceRoutineType ISRType() const noexcept override
        {
            return InterruptServiceRoutineType::DEVICE;
        }

        const char *Name() const noexcept override
        {
            return descriptor_.name;
        }

        //  The line stays masked until the owner acks, so a level-triggered device can't storm while its driver
        //      isn't running.

        void HandleInterrupt() override
        {
            MaskInterrupt();
            doorbell_.Ring();

            const uint32_t route = route_.load(minstd::memory_order_acquire);

            if (route != NO_ROUTE)
            {
                GetChannel(static_cast<ChannelId>(route - 1)).Signal();
            }
        }

    private:
        UserDeviceDescriptor descriptor_{};
        bool present_ = false;
        uint64_t dma_memory_ = 0;

        minstd::atomic<uint32_t> owner_{NO_OWNER};
        minstd::atomic<uint32_t> route_{NO_ROUTE};
        task::IODoorbell doorbell_;
    };

    UserDevice user_devices[static_cast<uint32_t>(UserDeviceId::COUNT)];

    UserDevice &DeviceOf(UserDeviceId id)
    {
        return user_devices[static_cast<uint32_t>(id)];
    }

    //  The device that the caller's handle stands for, if it owns it.  Tasks that were never forked have process id 0, the same as
    //      NO_OWNER.

    UserDevice *OwnedDevice(const task::TaskImpl &task, uint32_t handle)
    {
        const minstd::optional<UserDeviceId> id = task.Grants().Device(handle);

        if (!id || !DeviceOf(*id).Present() || (task.ProcessId() == NO_OWNER) || !DeviceOf(*id).OwnedBy(task.ProcessId()))
        {
            return nullptr;
        }

        return &DeviceOf(*id);
    }

    bool OverlapsPresentDevice(const UserDeviceDescriptor &descriptor)
    {
        for (const UserDevice &other : user_devices)
        {
            if (other.Present() && (descriptor.registers_physical < other.Descriptor().registers_physical + other.Descriptor().registers_size) &&
                (other.Descriptor().registers_physical < descriptor.registers_physical + descriptor.registers_size))
            {
                return true;
            }
        }

        return false;
    }

    //  Where a process has the device that its 'handle' stands for.

    uint64_t DeviceWindow(UserDeviceId id, uint32_t handle)
    {
        return (id == UserDeviceId::FRAMEBUFFER) ? USER_FRAMEBUFFER_BASE : USER_DEVICE_BASE + (static_cast<uint64_t>(handle) * USER_DEVICE_SLOT);
    }

    //  Its registers, and its DMA memory if it has some, which is Normal non-cacheable: EL0 has no privilege to do the cache
    //      maintenance that the device's writes would otherwise need.

    bool MapDevice(AddressSpace &space, const UserDevice &device, uint64_t registers)
    {
        const UserDeviceDescriptor &descriptor = device.Descriptor();
        const MemoryAttribute attribute = (descriptor.id == UserDeviceId::FRAMEBUFFER) ? MemoryAttribute::NORMAL_NO_CACHING
                                                                                       : MemoryAttribute::DEVICE_NO_GATHER_NO_REORDER_EARLY_WRITE_ACK;

        if (!space.MapPages(registers, descriptor.registers_physical, descriptor.registers_size,
                            Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, attribute))
        {
            return false;
        }

        if ((descriptor.dma_size != 0) &&
            !space.MapPages(registers + DEVICE_DMA_OFFSET, device.DmaMemory(), descriptor.dma_size,
                            Stage2AccessPermission::EL1_READ_WRITE_EL0_READ_WRITE, false, false, MemoryAttribute::NORMAL_NO_CACHING))
        {
            space.UnmapPages(registers, descriptor.registers_size);
            return false;
        }

        return true;
    }

    void UnmapDevice(AddressSpace &space, const UserDeviceDescriptor &descriptor, uint64_t registers)
    {
        space.UnmapPages(registers, descriptor.registers_size);

        if (descriptor.dma_size != 0)
        {
            space.UnmapPages(registers + DEVICE_DMA_OFFSET, descriptor.dma_size);
        }
    }

    //  Zeroed, and gone from the caches: a dirty line written back later would overwrite what the device had put there.  The
    //      kernel doesn't touch the memory again.  0 if there is none left.

    uint64_t AllocateDmaMemory(uint64_t size)
    {
        MemoryPagePointer memory = MemoryModel::AllocateUserFrame(size);

        if (memory == 0)
        {
            return 0;
        }

        memset(static_cast<uint8_t *>(memory), 0, size);
        CleanAndInvalidateToPointOfCoherency(PhysicalToKernelVirtualAddress(memory.Physical()), size);

        return memory.Physical();
    }
}

void InitializeUserDevices()
{
    const RPIBoardType board = GetPlatformInfo().GetBoardType();

    for (uint32_t id = 0; id < static_cast<uint32_t>(UserDeviceId::COUNT); id++)
    {
        UserDeviceDescriptor descriptor;

        if (!FindUserDevice(board, static_cast<UserDeviceId>(id), descriptor))
        {
            continue;
        }

        //  The controller the platform drives the card with, which under QEMU's raspi4b isn't the registry's EMMC2.

        if (descriptor.id == UserDeviceId::SD_CARD)
        {
            descriptor.registers_physical = KernelVirtualAddressToPhysical(reinterpret_cast<uint64_t>(GetPlatformInfo().GetEMMCBase()));
        }

        if (descriptor.id == UserDeviceId::FRAMEBUFFER)
        {
            const VideoFrameBuffer &framebuffer = GetVideoFrameBuffer();

            if (!framebuffer.IsAllocated())
            {
                continue;
            }

            descriptor.registers_physical = framebuffer.PhysicalBase();
            descriptor.registers_size = framebuffer.ScreenPagesInBytes();
        }

        //  Two owners must never share registers.  Under QEMU's raspi4b the SD card takes the controller that is the
        //      WiFi chip's on hardware, so the WiFi device is absent there.

        if (OverlapsPresentDevice(descriptor))
        {
            continue;
        }

        UserDevice &device = user_devices[id];

        if (descriptor.dma_size != 0)
        {
            device.SetDmaMemory(AllocateDmaMemory(descriptor.dma_size));

            if (device.DmaMemory() == 0)
            {
                LogError("User device '%s': no memory for its DMA\n", descriptor.name);
                continue;
            }
        }

        device.SetDescriptor(descriptor);

        //  Registering enables the line; it stays masked until a driver opens the device.

        if (device.HasInterrupt())
        {
            if (!GetExceptionManager().AddInterruptServiceRoutine(&device, CoreList(CoreList::CoreID::CORE0)))
            {
                LogError("User device '%s': its ISR could not be registered\n", descriptor.name);
            }

            device.MaskInterrupt();
        }
    }
}

int OpenUserDevice(task::TaskImpl &task, const char *name, uint32_t &handle, uint64_t &registers)
{
    UserDeviceDescriptor descriptor;

    if (!FindUserDevice(GetPlatformInfo().GetBoardType(), name, descriptor) || !user_devices[static_cast<uint32_t>(descriptor.id)].Present())
    {
        return DEVICE_NOT_FOUND;
    }

    descriptor = user_devices[static_cast<uint32_t>(descriptor.id)].Descriptor();

    const minstd::optional<uint32_t> granted = task.Grants().HandleOf(descriptor.id);

    if (!granted)
    {
        return DEVICE_NOT_PERMITTED;
    }

    UserDevice &device = DeviceOf(descriptor.id);
    const uint64_t window = DeviceWindow(descriptor.id, *granted);
    const uint32_t process_id = task.ProcessId();
    AddressSpace *space = task.UserAddressSpace();

    //  Owned but not mapped: given to it in a driver swap.

    const bool reopened = device.OwnedBy(process_id) && (space != nullptr) && space->IsMapped(window);

    if (!device.Claim(process_id))
    {
        return DEVICE_BUSY;
    }

    handle = *granted;
    registers = window;

    if (reopened)
    {
        return DEVICE_SUCCESS;
    }

    if ((space == nullptr) || !MapDevice(*space, device, window))
    {
        device.Release(process_id);
        return DEVICE_NO_MEMORY;
    }

    if (device.HasInterrupt())
    {
        device.Doorbell().Discard();
        device.UnmaskInterrupt();
    }

    return DEVICE_SUCCESS;
}

int WaitForUserDeviceInterrupt(task::TaskImpl &task, uint32_t handle, uint64_t timeout_microseconds)
{
    UserDevice *device = OwnedDevice(task, handle);

    if (device == nullptr)
    {
        return DEVICE_INVALID_HANDLE;
    }

    if (!device->HasInterrupt())
    {
        return DEVICE_NO_INTERRUPT;
    }

    if (timeout_microseconds == DEVICE_WAIT_FOREVER)
    {
        device->Doorbell().Wait(task::WaitReason::INTERRUPT);
        return DEVICE_SUCCESS;
    }

    //  Clamped so a value past INT64_MAX can't turn negative.

    const uint64_t clamped = (timeout_microseconds > static_cast<uint64_t>(INT64_MAX)) ? static_cast<uint64_t>(INT64_MAX) : timeout_microseconds;

    return device->Doorbell().Wait(task::WaitReason::INTERRUPT, microseconds(static_cast<int64_t>(clamped))) ? DEVICE_SUCCESS : DEVICE_TIMED_OUT;
}

int AcknowledgeUserDeviceInterrupt(task::TaskImpl &task, uint32_t handle)
{
    UserDevice *device = OwnedDevice(task, handle);

    if (device == nullptr)
    {
        return DEVICE_INVALID_HANDLE;
    }

    if (!device->HasInterrupt())
    {
        return DEVICE_NO_INTERRUPT;
    }

    device->UnmaskInterrupt();

    return DEVICE_SUCCESS;
}

int RouteUserDeviceInterrupt(task::TaskImpl &task, uint32_t device_handle, uint32_t channel_handle)
{
    UserDevice *device = OwnedDevice(task, device_handle);
    const minstd::optional<ChannelId> channel = ServedChannel(task, channel_handle);

    if ((device == nullptr) || !channel)
    {
        return DEVICE_INVALID_HANDLE;
    }

    if (!device->HasInterrupt())
    {
        return DEVICE_NO_INTERRUPT;
    }

    device->RouteTo(*channel);

    return DEVICE_SUCCESS;
}

//  Through a bounce buffer in the kernel, so EL2 never touches a user page that could be unmapped under it.  A read's
//      buffer is checked writable before the device is touched, so the data isn't consumed and then lost.

int TransferUserDevice(task::TaskImpl &task, uint32_t handle, uint64_t offset, uint64_t user_buffer, uint32_t words, uint32_t direction)
{
    UserDevice *device = OwnedDevice(task, handle);

    if (device == nullptr)
    {
        return DEVICE_INVALID_HANDLE;
    }

    const UserDeviceDescriptor &descriptor = device->Descriptor();

    if ((offset >= descriptor.registers_size) || ((offset % 4) != 0) || (words == 0) || (words > DEVICE_TRANSFER_MAX_WORDS) ||
        ((direction != DEVICE_TRANSFER_TO_BUFFER) && (direction != DEVICE_TRANSFER_TO_DEVICE)))
    {
        return DEVICE_NOT_SUPPORTED;
    }

    alignas(64) uint32_t bounce[DEVICE_TRANSFER_MAX_WORDS] = {};
    const size_t length = static_cast<size_t>(words) * sizeof(uint32_t);
    const bool to_device = (direction == DEVICE_TRANSFER_TO_DEVICE);

    if (to_device ? !task::CopyToKernelSpaceFromUserSpace(bounce, user_buffer, length)
                  : !task::CopyToUserSpaceFromKernelSpace(user_buffer, bounce, length))
    {
        return DEVICE_BAD_ADDRESS;
    }

    const int64_t result = Hypervisor::DeviceTransfer(descriptor.registers_physical + offset, bounce, words, to_device);

    if (result == HVC_DEVICE_FAULT)
    {
        return DEVICE_FAULTED;
    }

    if (result != HVC_SUCCESS)
    {
        return DEVICE_NOT_SUPPORTED;
    }

    if (!to_device && !task::CopyToUserSpaceFromKernelSpace(user_buffer, bounce, length))
    {
        return DEVICE_BAD_ADDRESS;
    }

    return DEVICE_SUCCESS;
}

bool PrepareUserDevices(task::TaskImpl &task)
{
    AddressSpace *space = task.UserAddressSpace();

    for (uint32_t handle = 0; handle < task.Grants().Devices().size(); handle++)
    {
        const UserDevice &device = DeviceOf(*task.Grants().Device(handle));

        if (!device.Present())
        {
            continue;
        }

        const UserDeviceDescriptor &descriptor = device.Descriptor();
        const uint64_t registers = DeviceWindow(descriptor.id, handle);

        if ((space == nullptr) || !space->PrepareTables(registers, descriptor.registers_size) ||
            ((descriptor.dma_size != 0) && !space->PrepareTables(registers + DEVICE_DMA_OFFSET, descriptor.dma_size)))
        {
            return false;
        }
    }

    return true;
}

void SurrenderUserDevices(task::TaskImpl &task)
{
    for (uint32_t handle = 0; handle < task.Grants().Devices().size(); handle++)
    {
        UserDevice *device = OwnedDevice(task, handle);

        if (device == nullptr)
        {
            continue;
        }

        if (device->HasInterrupt())
        {
            device->MaskInterrupt();
        }

        device->ClearRoute();
        UnmapDevice(*task.UserAddressSpace(), device->Descriptor(), DeviceWindow(device->Descriptor().id, handle));
    }
}

bool ReassignUserDevices(const UserDeviceSet &devices, uint32_t from, uint32_t to)
{
    return devices.ForEach([from, to](UserDeviceId id) { return DeviceOf(id).Reassign(from, to); });
}

void ReleaseUserDevices(uint32_t process_id)
{
    for (UserDevice &device : user_devices)
    {
        if (!device.Present() || !device.OwnedBy(process_id))
        {
            continue;
        }

        if (device.HasInterrupt())
        {
            device.MaskInterrupt();
        }

        device.Release(process_id);
    }
}

uint64_t UserDeviceDmaPhysical(UserDeviceId id)
{
    return (id < UserDeviceId::COUNT) ? user_devices[static_cast<uint32_t>(id)].DmaMemory() : 0;
}

uint32_t UserDeviceOwner(UserDeviceId id)
{
    return (id < UserDeviceId::COUNT) ? user_devices[static_cast<uint32_t>(id)].Owner() : 0;
}

UserDeviceSet DevicesOwnedBy(uint32_t process_id)
{
    UserDeviceSet owned;

    for (const UserDevice &device : user_devices)
    {
        if (device.Present() && (process_id != NO_OWNER) && device.OwnedBy(process_id))
        {
            owned.Add(device.Descriptor().id);
        }
    }

    return owned;
}
