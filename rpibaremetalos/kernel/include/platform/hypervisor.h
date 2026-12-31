// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <bytes>

#include "hypervisor_config.h"
#include "uapi/management.h"

//  Calls into the EL2 hypervisor (hvc #0, SMCCC register convention).  start.S refuses to boot without a compatible
//      hypervisor, so no call needs a "present?" check.

typedef enum class HypervisorUpdateResult : uint32_t
{
    SUCCESS = 0,
    BUSY = HYPERVISOR_UPDATE_BUSY,
    NOT_SUPPORTED = HYPERVISOR_UPDATE_NOT_SUPPORTED, //  the running hypervisor has another ABI major
    IMAGE_REJECTED = HYPERVISOR_UPDATE_IMAGE_REJECTED, //  by the kernel's header check or by EL2; the old hypervisor still runs
    SIGNATURE_REJECTED = HYPERVISOR_UPDATE_SIGNATURE_REJECTED,
    VERSION_TOO_OLD = HYPERVISOR_UPDATE_VERSION_TOO_OLD, //  signed, but below the running hypervisor's minimum version
    FORK_FAILED = HYPERVISOR_UPDATE_FORK_FAILED,    //  a joining task couldn't be started; the update was aborted
    ABORTED = HYPERVISOR_UPDATE_ABORTED,        //  a core didn't join in time; the old hypervisor still runs
    INTERNAL_ERROR = HYPERVISOR_UPDATE_INTERNAL_ERROR, //  an unexpected HVC result, or the cores disagreed on the outcome
} HypervisorUpdateResult;

class Hypervisor
{
public:
    Hypervisor() = delete;

    struct VersionInfo
    {
        uint32_t major;
        uint32_t minor;
        uint32_t abi_major;
        uint32_t abi_minor;
    };

    struct CallResult
    {
        int64_t x0;
        uint64_t x1;
        uint64_t x2;
        uint64_t x3;
    };

    static VersionInfo Version();

    //  Prints through EL2, independently of the kernel's UART driver.  Serialized against other ConsoleWrite calls
    //      with a spin lock, so not for interrupt handlers; kernel printf output can still interleave with it.

    static void ConsoleWrite(const char *text, size_t length);

    //  Stage-2 protection.  Core 0 calls StartStage2 once, before the task manager starts: it donates the MMU
    //      manager's pool to EL2 and turns stage-2 on for this core.  Every other core calls EnableStage2OnThisCore
    //      before it runs any task.  Both return an HVC result code.  The framebuffer, physical, is the one part of
    //      the VideoCore's memory that stays mapped; it must be allocated before StartStage2.  From then on nothing can
    //      write the kernel's code and read-only data, whatever its own page tables say.

    static int64_t StartStage2(uint64_t framebuffer_physical, uint64_t framebuffer_size);
    static int64_t EnableStage2OnThisCore();
    static bool Stage2EnabledOnCore(uint32_t core);

    //  The raw HVCs behind them, for the ABI tests.  The framebuffer counts only on the call that builds the tables.

    static int64_t MemoryDonate(uint64_t physical_address, uint64_t size);
    static int64_t Stage2Enable(uint64_t ram_size, uint64_t framebuffer_physical = 0, uint64_t framebuffer_size = 0);

    //  Once stage-2 is on, the VideoCore mailbox's registers are EL2's: a property message goes through MailboxCall,
    //      which sends the message at 'physical_address' (16-byte aligned, in the kernel's RAM, non-cacheable or
    //      cleaned to the point of coherency) and leaves the reply in it.  Returns an HVC result code;
    //      HVC_INVALID_PARAMETER for a malformed message or a tag EL2 refuses, HVC_TIMED_OUT after
    //      HVC_MAILBOX_TIMEOUT_MS.  It may block, so never call it with interrupts masked: the lock it takes is a
    //      plain spin lock, and its holder may be a preempted task on this core.
    //
    //  MailboxStep is one raw MAILBOX_CALL, for the ABI tests.

    static bool MailboxThroughEl2();
    static int64_t MailboxCall(uint64_t physical_address, uint32_t size);
    static int64_t MailboxStep(uint64_t physical_address, uint32_t size, uint64_t mode);

    //  DEVICE_TRANSFER: 'words' 32-bit accesses to the data port at physical 'port', moving them to or from 'buffer',
    //      which must be 4-byte aligned in the kernel's RAM.  The cache maintenance EL2's uncached accesses need is done
    //      here, so a buffer stage-2 denies faults in the kernel instead of being refused.  Returns an HVC result code: HVC_INVALID_PARAMETER for a port, buffer or count EL2 refuses,
    //      HVC_NOT_SUPPORTED before stage-2's tables are built.

    static int64_t DeviceTransfer(uint64_t port, void *buffer, uint32_t words, bool to_device);

    //  USB_WINDOW: the physical RAM the USB controller may DMA to, replacing any earlier window; size 0 clears it.
    //      Returns an HVC result code: HVC_NOT_SUPPORTED before stage-2's tables are built or on a board without a
    //      mediated USB controller, HVC_INVALID_PARAMETER for a base or size EL2 refuses.

    static int64_t UsbWindow(uint64_t physical_base, uint64_t size);

    //  WIFI_POWER: the WiFi chip's power pin on the Pi 5; HVC_NOT_SUPPORTED on the others.

    static int64_t WiFiPower(bool on);

    //  Stage-2 maps only the device pages the kernel still uses once it is on: pins and clocks are set before.  For bringing up a board, Stage2Audit, before
    //      StartStage2, makes a blocked page pass through with a "HYP S2 AUDIT" line instead of faulting.  Lockdown,
    //      once, after the interrupt controllers are up, makes what routes the Pi 5's RP1 DMA and MSIs read-only:
    //      the root complex, MIP0 and the MSI-X table at [table_physical, + table_size).

    static int64_t Stage2Audit();
    static bool Stage2AuditOn();
    static int64_t Lockdown(uint64_t table_physical, uint64_t table_size);
    static bool LockedDown();

    //  Any function ID with x1-x7 as given.  For exercising the ABI; use the typed calls above otherwise.

    static CallResult Call(uint64_t function, const uint64_t (&arguments)[7]);

    //  One live update at a time: EL2 has a single staging slot.  LiveUpdate takes this itself; anything else that
    //      issues the update HVCs (the ABI tests) holds it around them.

    class UpdateLock
    {
    public:
        UpdateLock();
        ~UpdateLock();

        UpdateLock(const UpdateLock &) = delete;
        UpdateLock &operator=(const UpdateLock &) = delete;

        bool Acquired() const
        {
            return acquired_;
        }

    private:
        const bool acquired_;
    };

    //  Replaces the running hypervisor, on every core, with 'image', which is in the kernel's linear map; the kernel
    //      keeps running.  Holds every other core at EL2 for up to HVC_UPDATE_JOIN_TIMEOUT_MS, so console input
    //      typed meanwhile can be lost.  Blocks; for a kernel task only, as those never change core.

    static HypervisorUpdateResult LiveUpdate(minstd::byte_view image);

    //  The second half of LiveUpdate, after a successful UpdatePrepare: forks a joiner onto every other core, waits
    //      for them to start, commits, and joins them.  Masks IRQs on this core for up to a second and a half.  Cores in 'withheld_cores' get no joiner but stay in the
    //      mask, so COMMIT times out and aborts: for testing the abort path.

    static HypervisorUpdateResult CommitUpdate(uint64_t withheld_cores = 0);

    static const char *UpdateResultText(HypervisorUpdateResult result);

    //  The live-update HVCs, for LiveUpdate and the ABI tests.  Each returns an HVC result code.  'image' must be in
    //      the kernel's linear map, or the result is HVC_INVALID_PARAMETER; UpdatePrepare cleans it to the point of
    //      coherency, because EL2 reads it uncached.  UpdateJoin blocks this core at EL2 until UpdateCommit, on another
    //      core, releases or aborts the update.

    static int64_t UpdatePrepare(const void *image, size_t size);
    static int64_t UpdateJoin();
    static int64_t UpdateCommit(uint64_t joining_cores);

    //  The kernel's own check before UpdatePrepare.  EL2 validates the image fully, after copying it.

    static bool ImageHeaderAcceptable(const uint8_t *image, size_t size)
    {
        if ((size < HYPERVISOR_HDR_SIZE) || (size > HYPERVISOR_STAGING_SIZE))
        {
            return false;
        }

        const uint32_t magic = static_cast<uint32_t>(image[HYPERVISOR_HDR_MAGIC]) |
                               (static_cast<uint32_t>(image[HYPERVISOR_HDR_MAGIC + 1]) << 8) |
                               (static_cast<uint32_t>(image[HYPERVISOR_HDR_MAGIC + 2]) << 16) |
                               (static_cast<uint32_t>(image[HYPERVISOR_HDR_MAGIC + 3]) << 24);
        const uint32_t abi_major = static_cast<uint32_t>(image[HYPERVISOR_HDR_ABI_MAJOR]) |
                                   (static_cast<uint32_t>(image[HYPERVISOR_HDR_ABI_MAJOR + 1]) << 8);

        return (magic == HYPERVISOR_IMAGE_MAGIC) && (abi_major == HYPERVISOR_ABI_MAJOR);
    }

    //  Up to HVC_CONSOLE_WRITE_MAX bytes into the words carried in x2-x7, each little-endian.  Unused bytes are zero.

    static void PackConsoleChunk(const char *bytes, size_t length, uint64_t (&words)[HVC_CONSOLE_WRITE_WORDS])
    {
        for (uint64_t &word : words)
        {
            word = 0;
        }

        for (size_t i = 0; (i < length) && (i < HVC_CONSOLE_WRITE_MAX); i++)
        {
            words[i / 8] |= static_cast<uint64_t>(static_cast<uint8_t>(bytes[i])) << (8 * (i % 8));
        }
    }
};
