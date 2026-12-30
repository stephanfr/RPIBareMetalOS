// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "dwc2_host.h"

#include "system_calls.h"
#include "usb.h"
#include "user_devices.h"
#include "user_string.h"

namespace
{
    constexpr uint32_t QUIESCE_TIMEOUT_MS = 10;
    constexpr uint32_t HOST_MODE_SETTLE_MS = 25;
    constexpr uint32_t FLUSH_TIMEOUT_MS = 10;
    constexpr uint32_t PORT_POLL_MS = 100;
    constexpr uint32_t PORT_DEBOUNCE_MS = 100;
    constexpr uint32_t PORT_RESET_MS = 50;
    constexpr uint32_t PORT_ENABLE_TIMEOUT_MS = 100;
    constexpr uint32_t PORT_RECOVERY_MS = 10;
    constexpr uint32_t HALT_TIMEOUT_MS = 10;
    constexpr uint32_t INTERRUPT_WAIT_MS = 10;
    constexpr uint32_t CONTROL_TIMEOUT_MS = 1000;
    constexpr uint32_t TRANSFER_ATTEMPTS = 3;

    constexpr uint8_t REQUEST_TYPE_IN = 0x80;

    constexpr uint32_t RETRIED_ERRORS = DWC2_HCINT_XACTERR | DWC2_HCINT_BBLERR | DWC2_HCINT_DATATGLERR | DWC2_HCINT_FRMOVRUN;

    //  Orders the driver's stores to the non-cacheable DMA memory before the channel enable that lets the
    //      controller read them, and the controller's writes before the driver's reads once the channel has halted.

    void DataBarrier()
    {
        __asm__ volatile("dsb sy" ::: "memory");
    }

    constexpr uint32_t FIFO_DEPTH = 1024;
    constexpr uint32_t FIFO_MINIMUM = 3 * FIFO_DEPTH;

    uint64_t Ticks()
    {
        uint64_t ticks;

        __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));

        return ticks;
    }

    uint64_t TicksPerMillisecond()
    {
        uint64_t frequency;

        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

        return (frequency >= 1000) ? frequency / 1000 : 1;
    }

    void SleepMs(uint32_t milliseconds)
    {
        sc_Sleep(static_cast<uint64_t>(milliseconds) * 1000);
    }

    char *AppendText(char *next, const char *text)
    {
        while (*text != 0)
        {
            *next++ = *text++;
        }

        return next;
    }

    const char *SpeedName(uint32_t speed)
    {
        switch (speed)
        {
        case DWC2_SPEED_HIGH:
            return "high-speed";
        case DWC2_SPEED_FULL:
            return "full-speed";
        case DWC2_SPEED_LOW:
            return "low-speed";
        default:
            return "unknown";
        }
    }

    void LogRootPort(uint32_t speed)
    {
        char line[64];
        char *next = AppendText(line, "usb: root port connected, ");

        next = AppendText(next, SpeedName(speed));
        *next++ = '\n';
        *next = 0;

        sc_Write(line);
    }
} // namespace

Dwc2Host::Dwc2Host(uint32_t device, uint64_t registers, uint32_t bus_address)
    : device_(device),
      registers_(registers),
      bus_address_(bus_address),
      data_(registers + DEVICE_DMA_OFFSET)
{
}

uint32_t Dwc2Host::Read(uint32_t offset) const
{
    return DeviceRead32(registers_ + offset);
}

void Dwc2Host::Write(uint32_t offset, uint32_t value) const
{
    DeviceWrite32(registers_ + offset, value);
}

bool Dwc2Host::Identify(Dwc2Identity &identity) const
{
    const uint32_t core_id = Read(DWC2_GSNPSID);
    const uint32_t hardware_config_2 = Read(DWC2_GHWCFG2);
    const uint32_t hardware_config_3 = Read(DWC2_GHWCFG3);
    const uint32_t architecture = (hardware_config_2 >> 3) & 0x3;

    identity.core_id = core_id;
    identity.channels = ((hardware_config_2 >> 14) & 0xF) + 1;
    identity.fifo_words = hardware_config_3 >> 16;

    if (identity.channels > DWC2_MAX_CHANNELS)
    {
        identity.channels = DWC2_MAX_CHANNELS;
    }

    return ((core_id >> 16) == DWC2_CORE_ID) && (architecture == DWC2_ARCHITECTURE_INTERNAL_DMA);
}

bool Dwc2Host::Initialize()
{
    if (!Quiesce())
    {
        return false;
    }

    if (!EnterHostMode())
    {
        return false;
    }

    if (!SetUpFifos(Read(DWC2_GHWCFG3) >> 16))
    {
        return false;
    }

    SetUpInterrupts();

    //  Power the root port.  Every HPRT write starts from the read value with the W1C bits cleared, so a change bit
    //      that is set is never written back as a 1.

    uint32_t hprt = Read(DWC2_HPRT) & ~DWC2_HPRT_W1C;

    Write(DWC2_HPRT, hprt | DWC2_HPRT_PWR);

    return true;
}

bool Dwc2Host::Quiesce()
{
    Write(DWC2_GAHBCFG, 0);
    Write(DWC2_GINTMSK, 0);

    for (uint32_t channel = 0; channel < DWC2_MAX_CHANNELS; channel++)
    {
        if ((Read(DWC2_HCCHAR(channel)) & DWC2_HCCHAR_CHENA) == 0)
        {
            continue;
        }

        Write(DWC2_HCCHAR(channel), DWC2_HCCHAR_CHENA | DWC2_HCCHAR_CHDIS);

        const uint64_t deadline = Ticks() + (QUIESCE_TIMEOUT_MS * TicksPerMillisecond());

        while ((Read(DWC2_HCINT(channel)) & DWC2_HCINT_CHHLTD) == 0)
        {
            if (Ticks() >= deadline)
            {
                break;
            }
        }
    }

    for (uint32_t channel = 0; channel < DWC2_MAX_CHANNELS; channel++)
    {
        Write(DWC2_HCINT(channel), 0xFFFFFFFFu);
    }

    Write(DWC2_GINTSTS, 0xFFFFFFFFu);
    Write(DWC2_PCGCCTL, 0);

    return true;
}

bool Dwc2Host::EnterHostMode()
{
    uint32_t gusbcfg = Read(DWC2_GUSBCFG);

    gusbcfg &= ~(DWC2_GUSBCFG_SRPCAP | DWC2_GUSBCFG_HNPCAP | DWC2_GUSBCFG_FORCEDEVMODE);
    gusbcfg |= DWC2_GUSBCFG_FORCEHOSTMODE;

    Write(DWC2_GUSBCFG, gusbcfg);

    SleepMs(HOST_MODE_SETTLE_MS);

    return (Read(DWC2_GINTSTS) & DWC2_GINTSTS_CURMOD) != 0;
}

bool Dwc2Host::SetUpFifos(uint32_t fifo_words)
{
    uint32_t depth = FIFO_DEPTH;

    if (fifo_words < FIFO_MINIMUM)
    {
        depth = fifo_words / 3;
    }

    Write(DWC2_GRXFSIZ, depth);
    Write(DWC2_GNPTXFSIZ, (depth << 16) | depth);
    Write(DWC2_HPTXFSIZ, (depth << 16) | (2 * depth));

    //  Flush the TX FIFOs, then the RX FIFO.  A timeout is a warning, not a failure: the same code runs on hardware
    //      and on QEMU, whose flushes do nothing.

    Write(DWC2_GRSTCTL, DWC2_GRSTCTL_TXFFLSH | DWC2_GRSTCTL_TXFNUM_ALL);

    uint64_t deadline = Ticks() + (FLUSH_TIMEOUT_MS * TicksPerMillisecond());

    while ((Read(DWC2_GRSTCTL) & DWC2_GRSTCTL_TXFFLSH) != 0)
    {
        if (Ticks() >= deadline)
        {
            sc_Write("usb: TX FIFO flush timed out\n");
            break;
        }
    }

    Write(DWC2_GRSTCTL, DWC2_GRSTCTL_RXFFLSH);

    deadline = Ticks() + (FLUSH_TIMEOUT_MS * TicksPerMillisecond());

    while ((Read(DWC2_GRSTCTL) & DWC2_GRSTCTL_RXFFLSH) != 0)
    {
        if (Ticks() >= deadline)
        {
            sc_Write("usb: RX FIFO flush timed out\n");
            break;
        }
    }

    return true;
}

void Dwc2Host::SetUpInterrupts()
{
    Write(DWC2_HCFG, 0);
    Write(DWC2_GAHBCFG, DWC2_GAHBCFG_DMAEN);
    Write(DWC2_HAINTMSK, 0xFF);

    for (uint32_t channel = 0; channel < DWC2_MAX_CHANNELS; channel++)
    {
        Write(DWC2_HCINTMSK(channel), DWC2_HCINT_CHHLTD | DWC2_HCINT_AHBERR);
    }

    Write(DWC2_GINTMSK, DWC2_GINTSTS_PRTINT | DWC2_GINTSTS_HCHINT | DWC2_GINTSTS_DISCONNINT);
    Write(DWC2_GAHBCFG, DWC2_GAHBCFG_DMAEN | DWC2_GAHBCFG_GLBLINTRMSK);
}

void Dwc2Host::ClearPortChanges()
{
    //  Writing the change bits back as 1 clears them; ENA is written as 0, which leaves the port as it is.

    const uint32_t hprt = Read(DWC2_HPRT);

    Write(DWC2_HPRT, hprt & ~DWC2_HPRT_ENA);
}

bool Dwc2Host::ResetRootPort()
{
    SleepMs(PORT_DEBOUNCE_MS);

    uint32_t hprt = Read(DWC2_HPRT) & ~DWC2_HPRT_W1C;

    Write(DWC2_HPRT, hprt | DWC2_HPRT_RST);

    SleepMs(PORT_RESET_MS);

    hprt = Read(DWC2_HPRT) & ~DWC2_HPRT_W1C;

    Write(DWC2_HPRT, hprt & ~DWC2_HPRT_RST);

    const uint64_t deadline = Ticks() + (PORT_ENABLE_TIMEOUT_MS * TicksPerMillisecond());

    while ((Read(DWC2_HPRT) & DWC2_HPRT_ENA) == 0)
    {
        if (Ticks() >= deadline)
        {
            sc_Write("usb: the root port did not enable after its reset\n");
            return false;
        }
    }

    SleepMs(PORT_RECOVERY_MS);

    root_port_speed_ = (Read(DWC2_HPRT) & DWC2_HPRT_SPD_MASK) >> DWC2_HPRT_SPD_SHIFT;

    LogRootPort(root_port_speed_);

    ClearPortChanges();

    return true;
}

uint8_t Dwc2Host::DataByte(uint32_t offset) const
{
    if (offset >= USB_DMA_SIZE)
    {
        return 0;
    }

    return *reinterpret_cast<const volatile uint8_t *>(data_ + offset);
}

void Dwc2Host::SetDataByte(uint32_t offset, uint8_t value) const
{
    if (offset >= USB_DMA_SIZE)
    {
        return;
    }

    *reinterpret_cast<volatile uint8_t *>(data_ + offset) = value;
}

bool Dwc2Host::CopyToDma(uint32_t offset, const uint8_t *bytes, uint32_t length) const
{
    if ((offset > USB_DMA_SIZE) || (length > USB_DMA_SIZE - offset))
    {
        return false;
    }

    memcpy(reinterpret_cast<void *>(data_ + offset), bytes, length);

    return true;
}

bool Dwc2Host::CopyFromDma(uint32_t offset, uint8_t *bytes, uint32_t length) const
{
    if ((offset > USB_DMA_SIZE) || (length > USB_DMA_SIZE - offset))
    {
        return false;
    }

    memcpy(bytes, reinterpret_cast<const void *>(data_ + offset), length);

    return true;
}

void Dwc2Host::WriteDataWord(uint32_t offset, uint32_t value) const
{
    *reinterpret_cast<volatile uint32_t *>(data_ + offset) = value;
}

Dwc2Completion Dwc2Host::Transfer(uint32_t channel, const Dwc2Endpoint &endpoint, const Dwc2Stage &stage, uint32_t timeout_ms)
{
    const uint32_t max_packet = endpoint.max_packet_;

    if ((channel >= DWC2_MAX_CHANNELS) || (max_packet == 0) || (max_packet > USB_MAX_PACKET) ||
        ((stage.offset_ % 4) != 0) || (stage.offset_ > USB_DMA_SIZE - 2 * USB_MAX_TRANSFER) ||
        (stage.length_ > USB_MAX_TRANSFER))
    {
        return {Dwc2Result::BAD_REQUEST, 0, stage.pid_};
    }

    //  An IN stage takes whole packets, so its buffer must have room for the last one in full.

    const uint32_t size = stage.in_ ? ((stage.length_ + max_packet - 1) / max_packet) * max_packet : stage.length_;
    const uint32_t packets = (size == 0) ? 1 : (size + max_packet - 1) / max_packet;

    if ((size > USB_MAX_TRANSFER) || (packets > USB_MAX_TRANSFER / USB_MAX_PACKET) || (stage.offset_ + size > USB_DMA_SIZE))
    {
        return {Dwc2Result::BAD_REQUEST, 0, stage.pid_};
    }

    const uint32_t characteristics = max_packet | (endpoint.number_ << DWC2_HCCHAR_EPNUM_SHIFT) |
                                     (stage.in_ ? DWC2_HCCHAR_EPDIR_IN : 0) | (endpoint.type_ << DWC2_HCCHAR_EPTYPE_SHIFT) |
                                     DWC2_HCCHAR_MC_ONE | (endpoint.device_address_ << DWC2_HCCHAR_DEVADDR_SHIFT);

    for (uint32_t attempt = 0; attempt < TRANSFER_ATTEMPTS; attempt++)
    {
        Write(DWC2_HCSPLT(channel), 0);
        Write(DWC2_HCINT(channel), 0xFFFFFFFFu);
        Write(DWC2_HCDMA(channel), bus_address_ + stage.offset_);
        Write(DWC2_HCTSIZ(channel), size | (packets << DWC2_HCTSIZ_PKTCNT_SHIFT) | (stage.pid_ << DWC2_HCTSIZ_PID_SHIFT));

        DataBarrier();

        Write(DWC2_HCCHAR(channel), characteristics | DWC2_HCCHAR_CHENA);

        const uint32_t status = WaitForHalt(channel, timeout_ms);

        DataBarrier();

        if (status == 0)
        {
            HaltChannel(channel);
            return {Dwc2Result::TIMEOUT, 0, stage.pid_};
        }

        if ((status & DWC2_HCINT_XFERCOMPL) != 0)
        {
            const uint32_t transfer_size = Read(DWC2_HCTSIZ(channel));
            const uint32_t remaining = transfer_size & DWC2_HCTSIZ_XFERSIZE_MASK;
            const uint32_t moved = (remaining <= size) ? size - remaining : 0;

            return {Dwc2Result::SUCCESS, stage.in_ ? moved : stage.length_,
                    (transfer_size >> DWC2_HCTSIZ_PID_SHIFT) & DWC2_HCTSIZ_PID_MASK};
        }

        if ((status & DWC2_HCINT_STALL) != 0)
        {
            return {Dwc2Result::STALL, 0, DWC2_PID_DATA0};
        }

        if ((status & DWC2_HCINT_AHBERR) != 0)
        {
            sc_Write("usb: the bus refused a channel's DMA address\n");
            return {Dwc2Result::FAILED, 0, stage.pid_};
        }

        if ((status & RETRIED_ERRORS) == 0)
        {
            break;
        }
    }

    return {Dwc2Result::FAILED, 0, stage.pid_};
}

Dwc2Completion Dwc2Host::Control(const Dwc2Endpoint &endpoint, const UsbSetup &setup)
{
    if (setup.length_ > DWC2_CONTROL_DATA_SIZE)
    {
        return {Dwc2Result::BAD_REQUEST, 0, DWC2_PID_DATA0};
    }

    WriteDataWord(DWC2_SETUP_OFFSET, setup.request_type_ | (static_cast<uint32_t>(setup.request_) << 8) |
                                         (static_cast<uint32_t>(setup.value_) << 16));
    WriteDataWord(DWC2_SETUP_OFFSET + 4, setup.index_ | (static_cast<uint32_t>(setup.length_) << 16));

    Dwc2Completion completion =
        Transfer(0, endpoint, {.in_ = false, .pid_ = DWC2_PID_SETUP, .offset_ = DWC2_SETUP_OFFSET, .length_ = 8},
                 CONTROL_TIMEOUT_MS);

    if (completion.result_ != Dwc2Result::SUCCESS)
    {
        return completion;
    }

    const bool data_in = (setup.request_type_ & REQUEST_TYPE_IN) != 0;
    uint32_t actual = 0;

    if (setup.length_ > 0)
    {
        completion = Transfer(0, endpoint,
                              {.in_ = data_in, .pid_ = DWC2_PID_DATA1, .offset_ = DWC2_CONTROL_DATA_OFFSET, .length_ = setup.length_},
                              CONTROL_TIMEOUT_MS);

        if (completion.result_ != Dwc2Result::SUCCESS)
        {
            return completion;
        }

        actual = completion.actual_;
    }

    //  The status stage runs opposite to the data stage, and IN when there was none.

    completion = Transfer(0, endpoint,
                          {.in_ = (setup.length_ == 0) || !data_in, .pid_ = DWC2_PID_DATA1, .offset_ = DWC2_CONTROL_DATA_OFFSET, .length_ = 0},
                          CONTROL_TIMEOUT_MS);

    return {completion.result_, actual, DWC2_PID_DATA0};
}

//  The channel's interrupt status once it has halted, or 0 on a timeout.  Waits on the interrupt in bounded slices, so
//      a wake for something else, or a line still masked from an earlier wake, costs at most one slice.

uint32_t Dwc2Host::WaitForHalt(uint32_t channel, uint32_t timeout_ms)
{
    const uint64_t deadline = Ticks() + (static_cast<uint64_t>(timeout_ms) * TicksPerMillisecond());

    for (;;)
    {
        const uint32_t status = Read(DWC2_HCINT(channel));

        if ((status & DWC2_HCINT_CHHLTD) != 0)
        {
            Write(DWC2_HCINT(channel), status);
            sc_InterruptAck(device_);

            return status;
        }

        if (Ticks() >= deadline)
        {
            return 0;
        }

        sc_InterruptWait(device_, static_cast<uint64_t>(INTERRUPT_WAIT_MS) * 1000);

        //  Clear what else may have raised the line, so the ack below doesn't let it fire again at once.  The root
        //      port's state stays readable in HPRT for the next poll.

        Write(DWC2_GINTSTS, DWC2_GINTSTS_CONIDSTSCHNG | DWC2_GINTSTS_DISCONNINT);
        ClearPortChanges();
        sc_InterruptAck(device_);
    }
}

void Dwc2Host::HaltChannel(uint32_t channel)
{
    const uint32_t characteristics = Read(DWC2_HCCHAR(channel));

    if ((characteristics & DWC2_HCCHAR_CHENA) == 0)
    {
        return;
    }

    Write(DWC2_HCCHAR(channel), characteristics | DWC2_HCCHAR_CHENA | DWC2_HCCHAR_CHDIS);

    const uint64_t deadline = Ticks() + (HALT_TIMEOUT_MS * TicksPerMillisecond());

    while ((Read(DWC2_HCINT(channel)) & DWC2_HCINT_CHHLTD) == 0)
    {
        if (Ticks() >= deadline)
        {
            sc_Write("usb: a channel did not halt\n");
            break;
        }
    }

    Write(DWC2_HCINT(channel), 0xFFFFFFFFu);
}

RootPortEvent Dwc2Host::PollRootPort()
{
    const uint32_t hprt = Read(DWC2_HPRT);

    if ((hprt & DWC2_HPRT_CONNSTS) == 0)
    {
        ClearPortChanges();

        if (!root_port_connected_)
        {
            return RootPortEvent::NONE;
        }

        root_port_connected_ = false;
        sc_Write("usb: root port disconnected\n");

        return RootPortEvent::DISCONNECTED;
    }

    if (root_port_connected_ || !ResetRootPort())
    {
        return RootPortEvent::NONE;
    }

    root_port_connected_ = true;

    return RootPortEvent::CONNECTED;
}

void Dwc2Host::ServiceInterrupt()
{
    //  Clear the cause at the device before acknowledging: a line that is still asserted would fire again at once.

    for (uint32_t channel = 0; channel < DWC2_MAX_CHANNELS; channel++)
    {
        const uint32_t pending = Read(DWC2_HCINT(channel));

        if (pending != 0)
        {
            Write(DWC2_HCINT(channel), pending);
        }
    }

    Write(DWC2_GINTSTS, DWC2_GINTSTS_CONIDSTSCHNG | DWC2_GINTSTS_DISCONNINT);
    ClearPortChanges();

    sc_InterruptAck(device_);
}
