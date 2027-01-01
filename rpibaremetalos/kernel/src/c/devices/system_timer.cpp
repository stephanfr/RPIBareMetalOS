// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/system_timer.h"

#include <memory>

#include "asm_utility.h"
#include "devices/log.h"
#include "heaps.h"

#include "services/stats_db/task_statistics.h"

class SystemTimerImpl : public SystemTimer
{
public:
    SystemTimerImpl()
        : platform_info(GetPlatformInfo())
    {
    }

    nanoseconds Now() const override
    {
        uint32_t h;
        uint32_t l;

        //  The system timer is held in two 32 bit registers

        h = GetRegister(SystemTimerRegisters::SYSTEM_TIMER_HIGH);
        l = GetRegister(SystemTimerRegisters::SYSTEM_TIMER_LOW);

        //  Try again if the high value has changed.  This means that the low register may be wrong if the
        //      timer incremented the high value and reset the low value to zero in between the two reads above.

        if (h != GetRegister(SystemTimerRegisters::SYSTEM_TIMER_HIGH))
        {
            h = GetRegister(SystemTimerRegisters::SYSTEM_TIMER_HIGH);
            l = GetRegister(SystemTimerRegisters::SYSTEM_TIMER_LOW);
        }

        INSTRUCTION_CACHE_BARRIER;

        //  Return the 64 bit value

        return nanoseconds((((uint64_t)h << 32) | l) * 1000);
    }

    void Wait(nanoseconds delay) const override
    {
        auto start_time = Now();

        //  Insure the time is non-zero, because qemu does not emulate system timer.
        //      Left unchecked, a qemu VM would just loop forever here....

        if (start_time > nanoseconds::zero())
        {
            while (Now() - start_time < delay)
            {
            };
        }
    }

    void StartRecurringInterrupt(SystemTimerCompares compare_register,
                                 microseconds period) override
    {
        if (period == microseconds::zero())
        {
            return;
        }

        RecurringTimerConfig &config = GetRecurringTimerConfig(compare_register);

        config.running_ = true;
        config.period_ = period;

        config.next_interrupt_ = duration_cast<microseconds>(Now()) + period;

        SetNextInterrupt(compare_register, config);
    }

    void CancelRecurringInterrupt(SystemTimerCompares compare_register) override
    {
        RecurringTimerConfig &config = GetRecurringTimerConfig(compare_register);

        config.running_ = false;
        config.period_ = microseconds::zero();
    }

    void RescheduleRecurringInterrupt(SystemTimerCompares compare_register,
                                      microseconds new_period = microseconds::zero()) override
    {
        //  Acknowledge first: after the new compare value is written, this could wipe out its match.

        SetRegister(SystemTimerRegisters::SYSTEM_TIMER_CONTROL_STATUS, static_cast<uint32_t>(GetIRQMaskForCompareRegister(compare_register)));

        //  If the timer is still active, reschedule now

        RecurringTimerConfig &config = GetRecurringTimerConfig(compare_register);

        if (config.running_)
        {
            config.period_ = new_period > microseconds::zero() ? new_period : config.period_;

            //  If the new period is greater than zero, then set the next interrupt time

            if (config.period_ > microseconds::zero())
            {
                config.next_interrupt_ += config.period_;

                //  If we missed or are close to missing an interrupt, issue a warning and reschedule for the next period

                if (config.next_interrupt_ < (Now() + duration_cast<nanoseconds>(config.period_ / 10)))
                {
                    LogWarning("******Missed interrupt******\n");
                    system_stats::scheduler_missed_interrupts.Increment();
                    config.next_interrupt_ = duration_cast<microseconds>(Now() + config.period_);
                }

                SetNextInterrupt(compare_register, config);
            }
        }
    }

private:
    enum class SystemTimerRegisters : uint32_t
    {
        SYSTEM_TIMER_CONTROL_STATUS = 0x00003000,
        SYSTEM_TIMER_LOW = 0x00003004,
        SYSTEM_TIMER_HIGH = 0x00003008
    };

    enum class SystemTimerInterruptAcknowledgeMasks : uint32_t
    {
        TIMER_CS_COMPARE_0_MASK = 1,
        TIMER_CS_COMPARE_1_MASK = 2,
        TIMER_CS_COMPARE_2_MASK = 4,
        TIMER_CS_COMPARE_3_MASK = 8
    };

    constexpr static uint32_t NUM_SYSTEM_TIMER_COMPARE_REGISTERS = 4;

    const PlatformInfo &platform_info;

    struct RecurringTimerConfig
    {
        RecurringTimerConfig()
            : running_(false),
              next_interrupt_(0),
              period_(0)
        {
        }

        bool running_;

        microseconds next_interrupt_;
        microseconds period_;
    };

    RecurringTimerConfig recurring_timer_configs_[NUM_SYSTEM_TIMER_COMPARE_REGISTERS];

    RecurringTimerConfig &GetRecurringTimerConfig(SystemTimerCompares compare_register)
    {
        switch (compare_register)
        {
        case SystemTimerCompares::TIMER_COMPARE_0:
            return recurring_timer_configs_[0];

        case SystemTimerCompares::TIMER_COMPARE_1:
            return recurring_timer_configs_[1];

        case SystemTimerCompares::TIMER_COMPARE_2:
            return recurring_timer_configs_[2];

        case SystemTimerCompares::TIMER_COMPARE_3:
            return recurring_timer_configs_[3];
        }

        //  TODO Add error management for missing conversion if more compare registers are added.
    }

    //  The timer interrupts only when the low 32 bits of its count equal the compare register, so a time that passed before
    //      it was written would not come round again for 71 minutes.

    void SetNextInterrupt(SystemTimerCompares compare_register, RecurringTimerConfig &config)
    {
        SetCompareRegister(compare_register, static_cast<uint32_t>(config.next_interrupt_.count()));

        while (duration_cast<microseconds>(Now()) >= config.next_interrupt_)
        {
            system_stats::scheduler_missed_interrupts.Increment();
            config.next_interrupt_ = duration_cast<microseconds>(Now()) + config.period_;

            SetCompareRegister(compare_register, static_cast<uint32_t>(config.next_interrupt_.count()));
        }
    }

    uint32_t GetRegister(SystemTimerRegisters reg) const
    {
        return *((volatile uint32_t *)(platform_info.GetMMIOBase() + (uint32_t)reg));
    }

    void SetRegister(SystemTimerRegisters reg,
                     uint32_t value)
    {
        *((volatile uint32_t *)(platform_info.GetMMIOBase() + (uint32_t)reg)) = value;
    }

    void SetCompareRegister(SystemTimerCompares reg,
                            uint32_t value)
    {
        *((volatile uint32_t *)(platform_info.GetMMIOBase() + (uint32_t)reg)) = value;
    }

    SystemTimerInterruptAcknowledgeMasks GetIRQMaskForCompareRegister(SystemTimerCompares compare_register) const
    {
        switch (compare_register)
        {
        case SystemTimerCompares::TIMER_COMPARE_0:
            return SystemTimerInterruptAcknowledgeMasks::TIMER_CS_COMPARE_0_MASK;

        case SystemTimerCompares::TIMER_COMPARE_1:
            return SystemTimerInterruptAcknowledgeMasks::TIMER_CS_COMPARE_1_MASK;

        case SystemTimerCompares::TIMER_COMPARE_2:
            return SystemTimerInterruptAcknowledgeMasks::TIMER_CS_COMPARE_2_MASK;

        case SystemTimerCompares::TIMER_COMPARE_3:
            return SystemTimerInterruptAcknowledgeMasks::TIMER_CS_COMPARE_3_MASK;
        }

        //  TODO - add assert
    }
};

static SystemTimer *system_timer_ = nullptr;

SystemTimer &GetSystemTimer()
{
    if (system_timer_ == nullptr)
    {
        system_timer_ = static_new<SystemTimerImpl>();
    }

    return *system_timer_;
}
