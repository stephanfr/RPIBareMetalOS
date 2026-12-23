// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "isr/isr.h"

const char *ToString(Interrupts interrupt)
{
    switch (interrupt)
    {
    case Interrupts::CORE_HALT:
        return "CORE_HALT";
    case Interrupts::SWITCH_TASK:
        return "SWITCH_TASKS";
    case Interrupts::CORE_MAILBOX_0:
        return "CORE_MAILBOX_0";
    case Interrupts::CORE_MAILBOX_1:
        return "CORE_MAILBOX_1";
    case Interrupts::CORE_MAILBOX_2:
        return "CORE_MAILBOX_2";
    case Interrupts::CORE_MAILBOX_3:
        return "CORE_MAILBOX_3";
    case Interrupts::SYSTEM_TIMER_0:
        return "SYSTEM_TIMER_0";
    case Interrupts::SYSTEM_TIMER_1:
        return "SYSTEM_TIMER_1";
    case Interrupts::SYSTEM_TIMER_2:
        return "SYSTEM_TIMER_2";
    case Interrupts::SYSTEM_TIMER_3:
        return "SYSTEM_TIMER_3";
    case Interrupts::ARM_GENERIC_TIMER:
        return "ARM_GENERIC_TIMER";
    case Interrupts::ARM_VIRTUAL_TIMER:
        return "ARM_VIRTUAL_TIMER";
    case Interrupts::UART0:
        return "UART0";
    case Interrupts::WIFI_SDIO:
        return "WIFI_SDIO";
    case Interrupts::USB:
        return "USB";
    default:
        return "NO_SUCH_INTERRUPT";
    }
}
