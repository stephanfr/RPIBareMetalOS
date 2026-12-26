// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <stdint.h>

#include "heaps.h"

#include <fixed_string>
#include <string.h>
#include <string_view>
#include "asm_utility.h"
#include "psci.h"
#include "signed_image.h"

#include "net/network.h"
#include "platform/address_space_layout.h"
#include "platform/firmware_device_tree.h"
#include "platform/hypervisor.h"
#include "platform/kernel_command_line.h"
#include "platform/mmu_manager.h"
#include "platform/platform_info.h"
#include "platform/rpi5/rp1_interrupts.h"

#include "devices/character_io.h"
#include "devices/power_manager.h"
#include "devices/video/video_framebuffer.h"
#include "devices/std_streams.h"
#include "devices/user_devices.h"
#include "devices/wifi_proxy.h"
#include "task/channels.h"
#include "services/driver_manager.h"
#include "devices/scheduler_clock.h"

#include "devices/deadline_timer.h"

#include "isr/core_task_switch_isr.h"
#include "isr/deadline_timer_isr.h"
#include "isr/halt_core_isr.h"
#include "isr/system_timer_reschedule_isr.h"
#include "isr/task_switch_isr.h"
#include "platform/exception_manager.h"

#include "task/tasks.h"

#include "filesystem/filesystems.h"

#include "cli/cli.h"

#include "minimalstdio.h"

#include "asm_utility.h"

#include "task/task_manager_impl.h"

extern "C" void initialize_dynamic_heap();

namespace
{
    //  The return addresses in the frame records above this function, up to MAX_CALLERS.  The walk stops at a record
    //      that isn't on a kernel stack, so a broken chain ends it rather than faulting.

    void PrintCallers()
    {
        static constexpr uint32_t MAX_CALLERS = 6;
        static constexpr uint64_t MAX_FRAME_SIZE = 64 * 1024;

        const uint64_t *frame = static_cast<const uint64_t *>(__builtin_frame_address(0));

        for (uint32_t i = 0; i < MAX_CALLERS; i++)
        {
            const uint64_t here = reinterpret_cast<uint64_t>(frame);
            const uint64_t older = frame[0];

            printf(" %#lx", frame[1]);

            if ((older < KERNEL_VA_BASE) || ((older % alignof(uint64_t)) != 0) || (older <= here) || ((older - here) > MAX_FRAME_SIZE))
            {
                return;
            }

            frame = reinterpret_cast<const uint64_t *>(older);
        }
    }

    //  minstd reports a failed check here before acting on it.  Every reason but a contract violation then traps and
    //      the core stops, so those print through EL2, as a panic does.  'file' and 'line' are minstd's own: the
    //      return addresses name the caller (addr2line -e build/kernel8.elf ADDRESS...).

    void ReportLibraryFailure(const char *reason, const char *message, const char *file, int line)
    {
        if (minstd::string_view(reason) != "contract_violation")
        {
            UseEL2Console();
        }

        printf("minstd %s (%s) at %s:%d, called from", reason, message, file, line);
        PrintCallers();
        printf("\n");
    }
}

extern "C" void kernel_main()
{
    minstd::set_failure_hook(ReportLibraryFailure);

    printf("\n\nSEF RPI Bare Metal OS V0.01\n");

    printf("Running on RPI Version: %s\n", GetPlatformInfo().GetBoardTypeName());

    const Hypervisor::VersionInfo hypervisor_version = Hypervisor::Version();
    printf("Hypervisor v%u.%u (ABI %u.%u)\n", hypervisor_version.major, hypervisor_version.minor,
           hypervisor_version.abi_major, hypervisor_version.abi_minor);

    //  Any other EL3 checks nothing, and says so with a negative answer.

    const int64_t hypervisor_check = PSCICall(SUPERVISOR_SIP_BOOT_CHECK_TICKS, SIGNED_IMAGE_TYPE_HYPERVISOR);
    const int64_t kernel_check = PSCICall(SUPERVISOR_SIP_BOOT_CHECK_TICKS, SIGNED_IMAGE_TYPE_KERNEL);

    if ((hypervisor_check > 0) && (kernel_check > 0))
    {
        const int64_t ticks_per_millisecond = GetCounterFrequency() / 1000;

        printf("Signatures checked at EL3: hypervisor in %ld ms, kernel in %ld ms\n", hypervisor_check / ticks_per_millisecond,
               kernel_check / ticks_per_millisecond);
    }
    else
    {
        printf("Signatures NOT checked at EL3: supervisor.bin is not this build's\n");
    }

    const FirmwareDeviceTreeCapture &device_tree = GetFirmwareDeviceTreeCapture();

    if (device_tree.status == FirmwareDeviceTreeStatus::CAPTURED)
    {
        printf("Device tree: %u bytes from %#lx\n", GetFirmwareDeviceTree().TotalSize(), device_tree.physical_address);
    }
    else if (device_tree.status == FirmwareDeviceTreeStatus::REFUSED)
    {
        printf("Device tree at %#lx: refused, %s\n", device_tree.physical_address, ToString(device_tree.open_result));
    }
    else
    {
        printf("Device tree at %#lx: %s\n", device_tree.physical_address, ToString(device_tree.status));
    }

    static const char hvc_hello[] = "HYP console: hello from EL1\n";
    Hypervisor::ConsoleWrite(hvc_hello, sizeof(hvc_hello) - 1);

    //  stage2=audit on the command line, for bringing up a board: blocked device pages pass through, reported.

    minstd::fixed_string<MAX_KERNEL_COMMAND_LINE_VALUE> stage2_setting;

    if (KernelCommandLine::FindSetting("stage2", stage2_setting) && (strncmp(stage2_setting.c_str(), "audit", 6) == 0))
    {
        const int64_t audit_result = Hypervisor::Stage2Audit();

        printf((audit_result == HVC_SUCCESS) ? "Stage-2 AUDIT mode: blocked devices pass through, reported\n"
                                             : "Stage-2 audit mode refused: %d\n",
               static_cast<int>(audit_result));
    }

    //  Before the task manager starts, so no core runs a task, at EL0 or EL1, without stage-2.

    const int64_t stage2_result =
        Hypervisor::StartStage2(VideoFrameBuffer::AllocatedPhysicalBase(), VideoFrameBuffer::AllocatedSizeInBytes());

    if (stage2_result != HVC_SUCCESS)
    {
        printf("Stage-2 protection could not be enabled: %d\n", static_cast<int>(stage2_result));
        PowerManager().Halt();
    }

    printf("Stage-2 protection enabled\n");

    SetLogLevel(LogLevel::ERROR);

    //  Setup the ISRs

    SystemTimerRescheduleISR timerRescheduleISR;
    TaskSwitchISR taskSwitchISR;
    HaltCoreISR haltCoreISR;
    CoreTaskSwitchISR coreTaskSwitchISR;
    DeadlineTimerISR deadlineTimerISR;

    GetExceptionManager().AddInterruptServiceRoutine(&taskSwitchISR, CoreList(CoreList::CoreID::CORE0));
    GetExceptionManager().AddInterruptServiceRoutine(&timerRescheduleISR, CoreList(CoreList::CoreID::CORE0));
    GetExceptionManager().AddInterruptServiceRoutine(&haltCoreISR, CoreList(CoreList::CoreID::ALL_CORES));
    GetExceptionManager().AddInterruptServiceRoutine(&coreTaskSwitchISR, CoreList(CoreList::CoreID::ALL_CORES));

    DeadlineTimer::Disarm();
    GetExceptionManager().AddInterruptServiceRoutine(&deadlineTimerISR, CoreList(CoreList::CoreID::ALL_CORES));

    InitializeUserDevices();
    InitializeChannels();
    if (!InitializeNetwork())
    {
        printf("The network could not be initialized\n");
        PowerManager().Halt();
    }

    InitializeWiFi();

    //  This registers an ISR too.  The ISR map is not locked against concurrent dispatch, so every registration
    //      happens here, before interrupts flow.

    auto console = GetOSEntityRegistry().GetEntityByAlias<CharacterIODevice>("CONSOLE");

    if (console.Successful() && console->EnableInterruptDrivenInput())
    {
        printf("Console input is interrupt driven\n");
    }

    printf("ISRs started\n");

    //  The interrupt controllers, RP1's included, are set up: what routes RP1's DMA and MSIs can go read-only.  A
    //      failure leaves them writable, which test stage2 reports, rather than stopping the boot.

    const RP1InterruptController &rp1 = GetRP1InterruptController();
    const int64_t lockdown_result = Hypervisor::Lockdown(rp1.MSIXTablePhysical(), rp1.MSIXTableSize());

    if (lockdown_result == HVC_SUCCESS)
    {
        printf("Stage-2 lockdown done\n");
    }
    else
    {
        printf("Stage-2 lockdown failed: %d\n", static_cast<int>(lockdown_result));
    }

    //  Initialize the task manager

    task::TaskManagerImpl::Instance().Initialize();

    printf("Task Manager Initialized\n");

    printf("Starting recurring interrupt\n");

    EnableIRQs();
    printf("IRQs Enabled\n");

    GetSchedulerClock().Start(milliseconds{50});

    printf("Interrupts enabled\n");

    if (!StartDriverManager())
    {
        printf("Failed to start the driver manager\n");
    }

    StartNetworkTask();
    StartWiFiTask();

    if (!AwaitBundleDrivers())
    {
        printf("The console's or the SD card's driver is not serving\n");
    }

    //  The SD card's driver runs at EL0, so the filesystems mount once the driver manager has it serving.

    filesystems::MountSDCardFilesystems();

    JoinWiFiAtBoot();

    //  Start the command line interface

    EchoingCharacterIODevice echoing_stdin(*stdin, *stdout);

    auto boot_filesystem = filesystems::GetBootFilesystem();

    if (boot_filesystem.Failed())
    {
        printf("Failed to get boot filesystem\n");
        PowerManager().Halt();
    }

    NotifyBootFilesystemMounted();

    auto start_cli_result = cli::InitializeCommandLineInterface(echoing_stdin, boot_filesystem->Id(), minstd::fixed_string<>("/"));

    if (start_cli_result.Failed())
    {
        printf("Failed to start CLI\n");
        PowerManager().Halt();
    }

    cli::CommandLineInterface &cli = *start_cli_result;

    printf("Forking CLI\n");

    auto new_kernel_process = task::GetTaskManager().ForkKernelTask(&cli, "CLI");
    if (new_kernel_process.Failed())
    {
        printf("error while starting cli");
        return;
    }

    //  Nothing is left for this task to do.  Block for good rather than idle in WFI: a runnable task at priority 1
    //      competes with every task on core 0 and wins ties against tasks just woken there.

    DisableIRQs();

    while (1)
    {
        task::TaskImpl::GetTask().Block(task::WaitReason::EVENT, 0);
    }
}
