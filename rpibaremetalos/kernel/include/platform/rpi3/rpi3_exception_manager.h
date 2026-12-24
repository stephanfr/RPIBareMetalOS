// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "platform/exception_manager.h"
#include "platform/platform_info.h"

#include "devices/log.h"

#include <minimalstdio.h>

//  Enumerate the interrupt sources for the ARM Core.
//      These are described in the BCM2836 Peripherals manual QA7, section 4.10
//      Define an and operator to allow bitwise operations on the enum values.
//
//  For interprocessor interrupts, we use the core mailboxes.  At present mailbox 3
//      is used to send the IPI number to the correct core.  On RPI4 and later SOCs,
//      we use the GIC-400 SGI registers to send IPIs.

typedef enum class BCM2837ARMLocalInterruptSources : uint32_t
{
    NONE = 0x0000,
    CNTPSIRQ = 0x0001,
    CNTPNSIRQ = 0x0002,
    CNTHPIRQ = 0x0004,
    CNTVIRQ = 0x0008,
    MAILBOX_0 = 0x0010,
    MAILBOX_1 = 0x0020,
    MAILBOX_2 = 0x0040,
    MAILBOX_3 = 0x0080,
    ANY_MAILBOX = 0x00F0, //  OR of all mailbox interrupts
    GPU_INTERRUPT = 0x0100,
    PMU_INTERRUPT = 0x0200,
    AXI_OUTSTANDING = 0x0400,
    LOCAL_TIMER = 0x0800
} BCM2837ARMLocalInterruptSources;

inline BCM2837ARMLocalInterruptSources operator&(uint32_t lhs, BCM2837ARMLocalInterruptSources rhs)
{
    return static_cast<BCM2837ARMLocalInterruptSources>(lhs & static_cast<uint32_t>(rhs));
}

typedef enum class BCM2837ARMCoreLocalPeripheralRegisterOffsets : uint32_t
{
    GPU_INTERRUPT_ROUTING_OFFSET = 0x0C,
    CORE_TIMER_INTERRUPT_CONTROL_OFFSET = 0x40,
    MAILBOX_INTERRUPT_CONTROL_OFFSET = 0x50,
    INTERRUPT_SOURCE_OFFSET = 0x60,
    MAILBOX_WRITE_OFFSET = 0x80,
    MAILBOX_READ_CLEAR_OFFSET = 0xC0
} BCM2837ARMCoreLocalPeripheralRegisterOffsets;

typedef enum class BCM2837ARMCInterruptRequestRegisters
{
    REQUEST_BASIC_PENDING = 0x0000B200,
    REQUEST_PENDING_1 = 0x0000B204,
    REQUEST_PENDING_2 = 0x0000B208,
    FAST_INTERRUPT_REQUEST_PENDING = 0x0000B20C,
    ENABLE_IRQS_1 = 0x0000B210,
    ENABLE_IRQS_2 = 0x0000B214,
    ENABLE_BASIC_IRQS = 0x0000B218,
    DISABLE_IRQS_1 = 0x0000B21C,
    DISABLE_IRQS_2 = 0x0000B220,
    DISABLE_BASIC_IRQS = 0x0000B224
} BCM2837ARMCInterruptRequestRegisters;

//
//	System Timers 0 and 2 are reserved for the GPU on the 2837
//
//  Bit masks in the ARMC pending and enable registers: the system timers in bank 1, the PL011 (GPU IRQ 57)
//      in bank 2.  Read from the bank registers directly, not the basic-pending shortcut bits.
//

typedef enum class BCM2837Interrupts : uint32_t
{
    SYSTEM_TIMER_1 = 1u << 1,
    SYSTEM_TIMER_3 = 1u << 3,

    UART0 = 1u << (57 - 32),
    WIFI_SDIO = 1u << (62 - 32),
    USB = 1u << 9,
} BCM2837Interrupts;

class BCM2837ExceptionManager : public ExceptionManager
{
public:
    BCM2837ExceptionManager()
        : platform_info(GetPlatformInfo())
    {
    }

    bool Initialize() override;

    bool SendInterprocessorInterrupt(uint32_t core_id, InterprocessorInterrupts ipi_id) override;

    bool AddInterruptServiceRoutine(InterruptServiceRoutine *isr, CoreList on_cores) override
    {
        return ExceptionManager::AddISR(isr, on_cores);
    }

    void HandleInterrupt() override;

private:
    static constexpr uint32_t IPI_MAILBOX_ID = 3;

    const PlatformInfo &platform_info;

    uint32_t GetRegister(BCM2837ARMCInterruptRequestRegisters reg)
    {
        return *((volatile uint32_t *)(platform_info.GetMMIOBase() + (uint32_t)reg));
    }

    void SetRegister(BCM2837ARMCInterruptRequestRegisters reg,
                     uint32_t value)
    {
        *((volatile uint32_t *)(platform_info.GetMMIOBase() + (uint32_t)reg)) = value;
    }

    uint32_t GetCoreLocalInterruptSource(uint32_t core)
    {
        volatile uint32_t *reg = reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::INTERRUPT_SOURCE_OFFSET + (core * 4));

        return *reg;
    }

    void SetCoreMailbox(uint32_t core, uint32_t mailbox_id, uint32_t value)
    {
        volatile uint32_t *reg = reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_WRITE_OFFSET + (core * 16) + (mailbox_id * 4));

        *reg = value;
    }

    void ResetCoreMailbox(uint32_t core, uint32_t mailbox_id, uint32_t value)
    {
        volatile uint32_t *reg = reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_READ_CLEAR_OFFSET + (core * 16) + (mailbox_id * 4));

        *reg = value;
    }

    uint32_t GetCoreMailbox(uint32_t core, uint32_t mailbox_id)
    {
        volatile uint32_t *reg = reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_READ_CLEAR_OFFSET + (core * 16) + (mailbox_id * 4));

        return *reg;
    }

    int32_t GetMailboxId(uint32_t interrupt_source)
    {
        switch (interrupt_source)
        {
        case static_cast<uint32_t>(BCM2837ARMLocalInterruptSources::MAILBOX_0):
            return 0;
        case static_cast<uint32_t>(BCM2837ARMLocalInterruptSources::MAILBOX_1):
            return 1;
        case static_cast<uint32_t>(BCM2837ARMLocalInterruptSources::MAILBOX_2):
            return 2;
        case static_cast<uint32_t>(BCM2837ARMLocalInterruptSources::MAILBOX_3):
            return 3;
        default:
            return -1;
        }
    }

    bool EnableInterrupt(Interrupts interrupt_to_enable, CoreList on_cores) override
    {
        switch (interrupt_to_enable)
        {
        case Interrupts::NO_SUCH_INTERRUPT:
        case Interrupts::SYSTEM_TIMER_0:
        case Interrupts::SYSTEM_TIMER_2:
        case Interrupts::ARM_GENERIC_TIMER:
            return false;

        case Interrupts::CORE_HALT: //  Already enabled in 'Initialize'
        case Interrupts::SWITCH_TASK:
            return true;

        case Interrupts::ARM_VIRTUAL_TIMER:
        {
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    //  Bit 3 routes this core's CNTVIRQ to its IRQ.  Read-modify-write: the register holds every
                    //      generic timer's routing for the core.

                    volatile uint32_t *timer_control = reinterpret_cast<volatile uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::CORE_TIMER_INTERRUPT_CONTROL_OFFSET + (4 * current_core));

                    *timer_control = *timer_control | static_cast<uint32_t>(BCM2837ARMLocalInterruptSources::CNTVIRQ);
                }
            }

            return true;
        }

        case Interrupts::CORE_MAILBOX_0:
        case Interrupts::CORE_MAILBOX_1:
        case Interrupts::CORE_MAILBOX_2:
        case Interrupts::CORE_MAILBOX_3:
        {
            uint32_t mailbox_bit_to_set = 0x00000001 << ((uint32_t)interrupt_to_enable - (uint32_t)Interrupts::CORE_MAILBOX_0);

            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    //  READ-MODIFY-WRITE.  One register holds the enable bits for all four mailboxes on this core;
                    //      a plain '=' turns the other three off, mailbox 3 -- the task-switch IPI -- included.

                    volatile uint32_t *mailbox_control = reinterpret_cast<volatile uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core));

                    *mailbox_control = *mailbox_control | mailbox_bit_to_set;
                }
            }
            return true;
        }


/*
        case Interrupts::CORE_MAILBOX_1:
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    *reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core)) = 0x00000001 << 1;
                }
            }
            return true;

        case Interrupts::CORE_MAILBOX_2:
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    *reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core)) = 0x00000001 << 2;
                }
            }
            return true;

        case Interrupts::CORE_MAILBOX_3:
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    *reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core)) = 0x00000001 << 3;
                }
            }
            return true;
*/

        case Interrupts::SYSTEM_TIMER_1:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::ENABLE_IRQS_1, (uint32_t)BCM2837Interrupts::SYSTEM_TIMER_1);
            return true;

        case Interrupts::SYSTEM_TIMER_3:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::ENABLE_IRQS_1, (uint32_t)BCM2837Interrupts::SYSTEM_TIMER_3);
            return true;

        //  GPU interrupts all reach core 0 (Initialize()), whatever on_cores asks for.

        case Interrupts::UART0:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::ENABLE_IRQS_2, (uint32_t)BCM2837Interrupts::UART0);
            return true;

        case Interrupts::WIFI_SDIO:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::ENABLE_IRQS_2, (uint32_t)BCM2837Interrupts::WIFI_SDIO);
            return true;

        case Interrupts::USB:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::ENABLE_IRQS_1, (uint32_t)BCM2837Interrupts::USB);
            return true;
        }

        return false;
    }

    bool DisableInterrupt(Interrupts interrupt_to_disable, CoreList on_cores) override
    {
        switch (interrupt_to_disable)
        {
        case Interrupts::NO_SUCH_INTERRUPT:
        case Interrupts::SYSTEM_TIMER_0:
        case Interrupts::SYSTEM_TIMER_2:
        case Interrupts::ARM_GENERIC_TIMER:
            return false;

        case Interrupts::CORE_HALT: 
        case Interrupts::SWITCH_TASK:
            return true;

        case Interrupts::CORE_MAILBOX_0:
        case Interrupts::CORE_MAILBOX_1:
        case Interrupts::CORE_MAILBOX_2:
        case Interrupts::CORE_MAILBOX_3:
        {
            uint32_t mailbox_bit_to_clear = ~(0x00000001 << ((uint32_t)interrupt_to_disable - (uint32_t)Interrupts::CORE_MAILBOX_0));

            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    volatile uint32_t *mailbox_control = reinterpret_cast<volatile uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core));

                    *mailbox_control = *mailbox_control & mailbox_bit_to_clear;
                }
            }
            return true;
        }

        case Interrupts::ARM_VIRTUAL_TIMER:
        {
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    volatile uint32_t *timer_control = reinterpret_cast<volatile uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::CORE_TIMER_INTERRUPT_CONTROL_OFFSET + (4 * current_core));

                    *timer_control = *timer_control & ~static_cast<uint32_t>(BCM2837ARMLocalInterruptSources::CNTVIRQ);
                }
            }
            return true;
        }


/*
        case Interrupts::CORE_MAILBOX_0:
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    *reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core)) = 0x00000001;
                }
            }
            return true;

        case Interrupts::CORE_MAILBOX_1:
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    *reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core)) = 0x00000001 << 1;
                }
            }
            return true;

        case Interrupts::CORE_MAILBOX_2:
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    *reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core)) = 0x00000001 << 2;
                }
            }
            return true;

        case Interrupts::CORE_MAILBOX_3:
            for (uint32_t current_core = 0; current_core < platform_info.GetNumberOfCores(); current_core++)
            {
                if (on_cores.Cores() & (1 << current_core))
                {
                    *reinterpret_cast<uint32_t *>(platform_info.GetARMLocalBase() + (uint32_t)BCM2837ARMCoreLocalPeripheralRegisterOffsets::MAILBOX_INTERRUPT_CONTROL_OFFSET + (4 * current_core)) = 0x00000001 << 3;
                }
            }
            return true;
*/

        case Interrupts::SYSTEM_TIMER_1:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::DISABLE_IRQS_1, (uint32_t)BCM2837Interrupts::SYSTEM_TIMER_1);
            return true;

        case Interrupts::SYSTEM_TIMER_3:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::DISABLE_IRQS_1, (uint32_t)BCM2837Interrupts::SYSTEM_TIMER_3);
            return true;

        case Interrupts::UART0:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::DISABLE_IRQS_2, (uint32_t)BCM2837Interrupts::UART0);
            return true;

        case Interrupts::WIFI_SDIO:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::DISABLE_IRQS_2, (uint32_t)BCM2837Interrupts::WIFI_SDIO);
            return true;

        case Interrupts::USB:
            SetRegister(BCM2837ARMCInterruptRequestRegisters::DISABLE_IRQS_1, (uint32_t)BCM2837Interrupts::USB);
            return true;
        }

        return false;
    }
};
