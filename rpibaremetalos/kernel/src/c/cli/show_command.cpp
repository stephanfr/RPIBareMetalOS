// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/show_command.h"

#include "asm_globals.h"
#include "asm_utility.h"
#include "psci.h"

#include "platform/firmware_device_tree.h"
#include "platform/platform_info.h"
#include "processor_cores.h"

#include "platform/kernel_command_line.h"

#include "devices/character_io.h"
#include "devices/physical_timer.h"

#include "utility/timespan_format.h"

#include "heaps.h"

#include <format>
#include <string.h>

extern CharacterIODevice *stdout;

namespace cli::commands
{
    //  Create instances of the individual show commands

    const CLIShowDiagnosticsCommand CLIShowDiagnosticsCommand::instance;
    const CLIShowDeviceTreeCommand CLIShowDeviceTreeCommand::instance;

    //  Create the top-level show command

    const CLIShowCommand CLIShowCommand::instance;

    //  Command to show diagnostics

    void CLIShowDiagnosticsCommand::ProcessToken(CommandParser &parser,
                                                 CLISessionContext &context) const
    {
        minstd::fixed_string<256> format_buffer;

        const PlatformInfo &platformInfo = GetPlatformInfo();

        minstd::fixed_string<128> board_revision;

        platformInfo.DecodeBoardRevision(board_revision);

        context.output_stream_ << "Board Info: \n";

        context.output_stream_ << minstd::format(format_buffer, "RPI Version: {}\n", platformInfo.GetBoardTypeName());
        context.output_stream_ << minstd::format(format_buffer, "Host: {}\n", ToString(platformInfo.GetHostType()));
        context.output_stream_ << minstd::format(format_buffer, "Board Model: {}\n", platformInfo.GetBoardModelNumber());
        context.output_stream_ << minstd::format(format_buffer, "Board Revision: {:#010x} : {}\n", platformInfo.GetBoardRevision(), board_revision.c_str());
        context.output_stream_ << minstd::format(format_buffer, "Board Serial Number: {}\n", platformInfo.GetBoardSerialNumber());
        context.output_stream_ << minstd::format(format_buffer, "Board MAC Address:  {}\n", platformInfo.GetBoardMACAddress());

        context.output_stream_ << "\nException Level Info:\n";
        context.output_stream_ << minstd::format(format_buffer, "Current Exception Level: {}\n", GetExceptionLevel());

        //  Which EL3 is answering SMCs.  Only our supervisor implements the SiP calls; anything
        //      else - the firmware's TF-A, an older supervisor.bin - returns NOT_SUPPORTED (-1).

        const int64_t supervisor_version = PSCICall(SUPERVISOR_SIP_VERSION);

        context.output_stream_ << "\nEL3 Info:\n";
        context.output_stream_ << minstd::format(format_buffer, "PSCI Version: {:#010x}\n", static_cast<uint32_t>(PSCICall(PSCI_VERSION)));

        if (supervisor_version > 0)
        {
            context.output_stream_ << minstd::format(format_buffer, "Supervisor Version: {}\n", supervisor_version);
            context.output_stream_ << minstd::format(format_buffer, "Supervisor PM Base: {:#x}\n", static_cast<uint64_t>(PSCICall(SUPERVISOR_SIP_PM_BASE)));
        }
        else
        {
            context.output_stream_ << minstd::format(format_buffer, "Supervisor Version: not reported ({}) - not this build's supervisor\n", supervisor_version);
        }

        context.output_stream_ << minstd::format(format_buffer, "PSCI SYSTEM_RESET supported: {}\n", PSCICall(PSCI_FEATURES, PSCI_SYSTEM_RESET) == PSCI_RET_SUCCESS ? "yes" : "no");

        context.output_stream_ << "\nTimer Info:\n";
        context.output_stream_ << minstd::format(format_buffer, "Counter Frequency (cntfrq_el0): {} Hz ({} ticks/ms)\n", GetCounterFrequency(), GetCounterFrequency() / 1000);

        char uptime_buffer[32]{};
        utility::FormatTimespan(PhysicalTimer::UptimeSinceBoot(), uptime_buffer, sizeof(uptime_buffer));
        context.output_stream_ << minstd::format(format_buffer, "Uptime: {}\n", uptime_buffer);

        context.output_stream_ << "\nMemory Info:\n";
        context.output_stream_ << minstd::format(format_buffer, "Memory Base Address {:#010x}\n", platformInfo.GetMemoryBaseAddress());
        context.output_stream_ << minstd::format(format_buffer, "Free Pages: {} of {}\n", GetMemoryManager().FreePages(), GetMemoryManager().NumberOfPages());

        //  The firmware reports VideoCore memory placement two different ways, and they answer
        //      two different questions -- the mailbox gives the VideoCore's own RAM reservation,
        //      while vc_mem.mem_size reads exactly 1024MB on every board, which is the size of
        //      the GPU-addressable aperture rather than any reservation.  Both are shown because
        //      a difference between them is expected, not a fault.  Only the mailbox value is
        //      used for placement (see AARCH64PlatformMemoryManager's constructor, and
        //      RPI5MemoryManager which overrides it with a constant from BCM2712's dma-ranges).

        context.output_stream_ << minstd::format(format_buffer, "VideoCore Memory (mailbox): base {:#010x} size {:#010x}\n",
                                                 __videocore_memory_base, __videocore_memory_size_in_bytes);

        uint32_t cmdline_vc_base;
        uint32_t cmdline_vc_size;

        if (KernelCommandLine::VideocoreMemoryBase(cmdline_vc_base) &&
            KernelCommandLine::VideocoreMemorySize(cmdline_vc_size))
        {
            context.output_stream_ << minstd::format(format_buffer, "VideoCore Memory (cmdline): base {:#010x} size {:#010x}\n", cmdline_vc_base, cmdline_vc_size);
        }
        else
        {
            context.output_stream_ << "VideoCore Memory (cmdline): not supplied\n";
        }

        context.output_stream_ << minstd::format(format_buffer, "Code Start: {}\n", (void *)&__start);
        context.output_stream_ << minstd::format(format_buffer, "BSS Start: {}\n", (void *)&__bss_start);
        context.output_stream_ << minstd::format(format_buffer, "BSS End: {}\n", (void *)&__bss_end);
        context.output_stream_ << minstd::format(format_buffer, "Init Array Start: {}\n", (void *)&__init_array_start);
        context.output_stream_ << minstd::format(format_buffer, "Init Array End: {}\n", (void *)&__init_array_end);
        context.output_stream_ << minstd::format(format_buffer, "Static Heap Reserved Space Start: {}\n", (void *)&__static_heap_start);
        context.output_stream_ << minstd::format(format_buffer, "Static Heap Reserved Space End: {}\n", (void *)&__static_heap_end);
//        context.output_stream_ << minstd::format(format_buffer, "Static Heap Reserved Space Size: {}\n", (uint32_t *)&__static_heap_size_in_bytes);       //  TODO - fix this after the virtual memory changes
        context.output_stream_ << minstd::format(format_buffer, "Static Heap Start: {}\n", (void *)&__static_heap_start);
        context.output_stream_ << minstd::format(format_buffer, "Static Heap End: {}\n", (void *)&__static_heap_end);
        context.output_stream_ << minstd::format(format_buffer, "Dynamic Heap Reserved Space Start: {}\n", (void *)&__dynamic_heap_start);
        context.output_stream_ << minstd::format(format_buffer, "Dynamic Heap Reserved Space End: {}\n", (void *)&__dynamic_heap_end);
//        context.output_stream_ << minstd::format(format_buffer, "Dynamic Heap Reserved Space Size: {}\n", (uint32_t *)&__dynamic_heap_size_in_bytes);
        context.output_stream_ << minstd::format(format_buffer, "Dynamic Heap Start: {}\n", (void *)&__dynamic_heap_start);
        context.output_stream_ << minstd::format(format_buffer, "Dynamic Heap End: {}\n", (void *)&__dynamic_heap_end);
        context.output_stream_ << minstd::format(format_buffer, "Filesystem Cache Heap Reserved Space Start: {}\n", (void *)&__filesystem_cache_heap_start);
        context.output_stream_ << minstd::format(format_buffer, "Filesystem Cache Heap Reserved Space End: {}\n", (void *)&__filesystem_cache_heap_end);
//        context.output_stream_ << minstd::format(format_buffer, "Filesystem Cache Heap Reserved Space Size: {}\n", (uint32_t *)&__filesystem_cache_heap_size_in_bytes);
        context.output_stream_ << minstd::format(format_buffer, "Filesystem Cache Heap Start: {}\n", (void *)&__filesystem_cache_heap_start);
        context.output_stream_ << minstd::format(format_buffer, "Filesystem Cache Heap End: {}\n", (void *)&__filesystem_cache_heap_end);
        context.output_stream_ << minstd::format(format_buffer, "Core Initialization Stack Top: {}\n", (void *)&__per_core_initialization_stack_top);
        context.output_stream_ << minstd::format(format_buffer, "Core Initialization Stack Bottom: {}\n", (void *)&__per_core_initialization_stack_bottom);
        context.output_stream_ << minstd::format(format_buffer, "Current Stack Location: {}\n", (void *)GetStackPointer());

        context.output_stream_ << "\nKernal Command Line: " << KernelCommandLine::RawCommandLine() << "\n";

        context.output_stream_ << "\nIO Mapping:\n";
        context.output_stream_ << minstd::format(format_buffer, "STDOUT mapped to: {}\n", (const char *)stdout->Name());

        context.output_stream_ << "\nCore Status:\n";
        context.output_stream_ << minstd::format(format_buffer, "Cores Available: {}\n", __number_of_cores_available);

        static constexpr const char *state_names[] = {
            "NotStarted", "StartedInEL3", "StartedInEL2", "ConfiguringStacks",
            "SpinningInEL1", "InitializingKernel", "JumpedToKernelMain",
            "JumpedToSecondaryMain", "WaitingInSecondaryMain", "ExecutingApp", "Parked"
        };

        for (uint32_t core = 0; core < __number_of_cores_available; core++)
        {
            uint32_t state = __core_state[core].load();
            const char *name = (state < 11) ? state_names[state] : "Unknown";
            context.output_stream_ << minstd::format(format_buffer, "  Core {}: {} ({})\n", core, name, state);
        }

        context.output_stream_ << "\n\n";
    }

    namespace
    {
        constexpr uint32_t MAX_CELLS_SHOWN = 16;
        constexpr uint32_t MAX_BYTES_SHOWN = 32;

        //  One or more NUL-terminated printable strings, none of them empty.

        bool IsStringList(const DeviceTreeProperty &property)
        {
            if ((property.length == 0) || (property.value[0] == 0) || (property.value[property.length - 1] != 0))
            {
                return false;
            }

            for (uint32_t i = 0; i < property.length; i++)
            {
                const uint8_t c = property.value[i];

                if ((c == 0) ? (property.value[i - 1] == 0) : ((c < 0x20) || (c > 0x7E)))
                {
                    return false;
                }
            }

            return true;
        }

        void ShowProperty(const DeviceTreeProperty &property, CLISessionContext &context)
        {
            minstd::fixed_string<128> format_buffer;

            context.output_stream_ << minstd::format(format_buffer, "  {}", property.name);

            if (property.length == 0)
            {
                context.output_stream_ << "\n";
                return;
            }

            context.output_stream_ << " = ";

            if (IsStringList(property))
            {
                const char *text = reinterpret_cast<const char *>(property.value);

                for (uint32_t i = 0; i < property.length; i += strnlen(text + i, property.length - i) + 1)
                {
                    context.output_stream_ << ((i == 0) ? "\"" : ", \"") << (text + i) << "\"";
                }
            }
            else if ((property.length % 4) == 0)
            {
                const uint32_t cells = property.length / 4;

                context.output_stream_ << "<";

                for (uint32_t i = 0; (i < cells) && (i < MAX_CELLS_SHOWN); i++)
                {
                    context.output_stream_ << minstd::format(format_buffer, (i == 0) ? "{:#010x}" : " {:#010x}",
                                                             DeviceTree::BigEndian32(property.value + 4 * i));
                }

                context.output_stream_ << ((cells > MAX_CELLS_SHOWN) ? " ...>" : ">");
            }
            else
            {
                context.output_stream_ << "[";

                for (uint32_t i = 0; (i < property.length) && (i < MAX_BYTES_SHOWN); i++)
                {
                    context.output_stream_ << minstd::format(format_buffer, (i == 0) ? "{:02x}" : " {:02x}",
                                                             static_cast<uint32_t>(property.value[i]));
                }

                context.output_stream_ << ((property.length > MAX_BYTES_SHOWN) ? " ...]" : "]");
            }

            context.output_stream_ << "\n";
        }
    } // namespace

    void CLIShowDeviceTreeCommand::ProcessToken(CommandParser &parser,
                                                CLISessionContext &context) const
    {
        minstd::fixed_string<128> format_buffer;

        const DeviceTree &tree = GetFirmwareDeviceTree();
        const FirmwareDeviceTreeCapture &capture = GetFirmwareDeviceTreeCapture();

        if (!tree.IsValid())
        {
            context.output_stream_ << minstd::format(format_buffer, "No device tree: {}\n", ToString(capture.status));
            return;
        }

        const char *path = parser.NextToken();

        if (path == nullptr)
        {
            path = "/";
        }

        DeviceTreeNode node;

        if (!tree.FindNode(path, node))
        {
            context.output_stream_ << minstd::format(format_buffer, "No node {}\n", path);
            return;
        }

        context.output_stream_ << minstd::format(format_buffer, "{} ({} bytes from {:#x})\n", path, tree.TotalSize(),
                                                 capture.physical_address);

        DeviceTreeProperty property;

        for (bool found = tree.FirstProperty(node, property); found; found = tree.NextProperty(property))
        {
            ShowProperty(property, context);
        }

        DeviceTreeNode child;

        for (bool found = tree.FirstChild(node, child); found; found = tree.NextSibling(child, child))
        {
            context.output_stream_ << "  " << tree.NodeName(child) << "/\n";
        }
    }
} // namespace cli::commands
