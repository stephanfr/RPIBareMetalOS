// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/ring_network_interface.h"

#include <string.h>

#include "asm_utility.h"
#include "net/ethernet.h"
#include "services/stats_db/kernel_statistic_ids.h"
#include "services/stats_db/system_stats.h"
#include "task/task_impl.h"

namespace
{
    using system_stats::KernelStatisticId;

    system_stats::KernelCounterStatistic<KernelStatisticId::NET_FRAMES_SENT>
        frames_sent("net", "frames_sent", "Frames handed to a NIC driver's transmit ring", 0);

    system_stats::KernelCounterStatistic<KernelStatisticId::NET_FRAMES_RECEIVED>
        frames_received("net", "frames_received", "Frames taken from a NIC driver's receive ring", 0);

    system_stats::KernelCounterStatistic<KernelStatisticId::NET_TRANSMIT_DROPS>
        transmit_drops("net", "transmit_drops", "Frames not sent: the link was down or the transmit ring full", 0);

    system_stats::KernelCounterStatistic<KernelStatisticId::NET_PROTOCOL_ERRORS>
        protocol_errors("net", "protocol_errors", "NIC drivers restarted for breaking the packet ring protocol", 0);

    //  Holds lock_ with IRQs off: a NIC's ring is never touched from an ISR, but the lock is a spinlock.

    class Guard
    {
    public:
        explicit Guard(SpinLock &lock)
            : irqs_(SaveAndDisableIRQs()),
              lock_(lock)
        {
            lock_.Lock();
        }

        ~Guard()
        {
            lock_.Unlock();
            RestoreIRQs(irqs_);
        }

        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;

    private:
        uint64_t irqs_;
        SpinLock &lock_;
    };

    constexpr uint32_t MIN_MTU = 68; //  IPv4's minimum

    NetworkInterface *interfaces[MAX_NETWORK_INTERFACES] = {};
    uint32_t interface_count = 0;
} // namespace

RingNetworkInterface::RingNetworkInterface(const char *name, ChannelId channel, DriverId driver)
    : name_(name),
      channel_(channel),
      driver_(driver)
{
}

void RingNetworkInterface::Attach(bool listen)
{
    {
        Guard guard(lock_);

        ring_.SetMemory(GetChannel(channel_).Memory() + CHANNEL_DATA_OFFSET);
    }

    if (listen)
    {
        SetChannelListener(channel_, this);
    }
}

bool RingNetworkInterface::Served() const
{
    return GetChannel(channel_).Server() != 0;
}

MACAddress RingNetworkInterface::Address() const
{
    Guard guard(lock_);

    return address_;
}

uint32_t RingNetworkInterface::MTU() const
{
    Guard guard(lock_);

    return mtu_;
}

bool RingNetworkInterface::LinkUp() const
{
    Guard guard(lock_);

    return link_up_ && !broken_;
}

bool RingNetworkInterface::MarkBroken()
{
    if (broken_)
    {
        return false;
    }

    broken_ = true;
    link_up_ = false;
    __atomic_fetch_add(&protocol_errors_, 1, __ATOMIC_RELAXED);
    protocol_errors.Increment();

    return true;
}

NetworkInterface::TransmitResult RingNetworkInterface::Transmit(const uint8_t *frame, size_t length)
{
    PacketRing::Result result;
    bool restart = false;

    {
        Guard guard(lock_);

        if (broken_)
        {
            transmit_drops.Increment();
            return TransmitResult::DRIVER_FAILED;
        }

        if (!link_up_ || !Served())
        {
            transmit_drops.Increment();
            return TransmitResult::LINK_DOWN;
        }

        result = ring_.Transmit(frame, length);

        if (result == PacketRing::Result::SUCCESS)
        {
            counters_.frames_sent++;
            counters_.bytes_sent += length;
            Trace(true, frame, length);
        }
        else if (result == PacketRing::Result::PROTOCOL_ERROR)
        {
            restart = MarkBroken();
        }
    }

    switch (result)
    {
    case PacketRing::Result::SUCCESS:
        frames_sent.Increment();
        GetChannel(channel_).Signal();
        return TransmitResult::SENT;

    case PacketRing::Result::FULL:
        transmit_drops.Increment();
        return TransmitResult::FULL;

    case PacketRing::Result::BAD_LENGTH:
        return TransmitResult::BAD_LENGTH;

    default:
        if (restart)
        {
            RestartDriver(driver_);
        }

        transmit_drops.Increment();
        return TransmitResult::DRIVER_FAILED;
    }
}

bool RingNetworkInterface::Receive(uint8_t *frame, size_t capacity, size_t &length)
{
    PacketRing::Result result;
    bool restart = false;

    {
        Guard guard(lock_);

        if (broken_)
        {
            return false;
        }

        result = ring_.Receive(frame, capacity, length);

        if (result == PacketRing::Result::SUCCESS)
        {
            counters_.frames_received++;
            counters_.bytes_received += length;
            Trace(false, frame, length);
        }
        else if (result == PacketRing::Result::PROTOCOL_ERROR)
        {
            restart = MarkBroken();
        }
    }

    if (restart)
    {
        RestartDriver(driver_);
        Notify();
    }

    if (result != PacketRing::Result::SUCCESS)
    {
        return false;
    }

    frames_received.Increment();

    return true;
}

InterfaceCounters RingNetworkInterface::Counters() const
{
    Guard guard(lock_);

    return counters_;
}

bool RingNetworkInterface::StartTrace()
{
    Guard guard(lock_);

    tracing_ = true;
    traced_ = 0;

    return true;
}

bool RingNetworkInterface::TracedFrame(uint32_t index, FrameTrace &frame) const
{
    Guard guard(lock_);

    if (index >= traced_)
    {
        return false;
    }

    frame = trace_[index];

    return true;
}

void RingNetworkInterface::Trace(bool outbound, const uint8_t *frame, size_t length)
{
    EthernetHeader header;

    if (!tracing_ || (traced_ >= TRACE_FRAMES) || !ParseEthernetHeader(frame, length, header) ||
        ((header.ethertype != ETHERTYPE_ARP) && ((header.ethertype != ETHERTYPE_IPV4) || IsGroupAddress(header.destination))))
    {
        return;
    }

    FrameTrace &entry = trace_[traced_++];

    entry.outbound = outbound;
    entry.length = static_cast<uint16_t>(length);
    memset(entry.bytes, 0, sizeof(entry.bytes));
    memcpy(entry.bytes, frame, (length < sizeof(entry.bytes)) ? length : sizeof(entry.bytes));
}

bool RingNetworkInterface::WaitForActivity(minstd::chrono::microseconds timeout)
{
    return activity_.Wait(task::WaitReason::DEVICE, timeout);
}

void RingNetworkInterface::SetActivityListener(NetworkActivityListener *listener)
{
    __atomic_store_n(&listener_, listener, __ATOMIC_RELEASE);
    Notify();
}

void RingNetworkInterface::Notify()
{
    activity_.Ring();

    NetworkActivityListener *listener = __atomic_load_n(&listener_, __ATOMIC_ACQUIRE);

    if (listener != nullptr)
    {
        listener->Activity();
    }
}

//  In the driver's sc_ChannelPost.  Restarting the driver from inside its own system call is safe: the kill takes
//      effect on its way back to EL0.

void RingNetworkInterface::Posted(const uint8_t *message, size_t length)
{
    uint32_t kind = 0;
    bool restart = false;

    if (length >= sizeof(kind))
    {
        memcpy(&kind, message, sizeof(kind));
    }

    {
        Guard guard(lock_);

        if (broken_)
        {
            return;
        }

        const bool received = (kind == PACKET_RING_POST_RECEIVED) && (length == sizeof(PacketRingReceivedPost));
        const bool status = (kind == PACKET_RING_POST_STATUS) && (length == sizeof(PacketRingStatusPost));

        if (status)
        {
            PacketRingStatusPost post;

            memcpy(&post, message, sizeof(post));

            if ((post.link_up <= 1) && (post.mtu >= MIN_MTU) && (post.mtu <= PACKET_RING_MAX_FRAME - ETHERNET_HEADER_SIZE))
            {
                link_up_ = (post.link_up == 1);
                mtu_ = post.mtu;
                address_ = MACAddress(post.mac);
            }
            else
            {
                restart = MarkBroken();
            }
        }
        else if (!received)
        {
            restart = MarkBroken();
        }
    }

    if (restart)
    {
        RestartDriver(driver_);
    }

    Notify();
}

void RingNetworkInterface::Released()
{
    {
        Guard guard(lock_);

        ring_.Reset();
        link_up_ = false;
        broken_ = false;
    }

    Notify();
}

bool RegisterNetworkInterface(NetworkInterface &interface)
{
    if (interface_count >= MAX_NETWORK_INTERFACES)
    {
        return false;
    }

    interfaces[interface_count++] = &interface;

    return true;
}

uint32_t NetworkInterfaceCount()
{
    return interface_count;
}

NetworkInterface *GetNetworkInterface(uint32_t index)
{
    return (index < interface_count) ? interfaces[index] : nullptr;
}

NetworkInterface *FindNetworkInterface(const char *name)
{
    for (uint32_t i = 0; i < interface_count; i++)
    {
        if (strncmp(interfaces[i]->Name(), name, 32) == 0)
        {
            return interfaces[i];
        }
    }

    return nullptr;
}

const char *ToString(NetworkInterface::TransmitResult result)
{
    switch (result)
    {
    case NetworkInterface::TransmitResult::SENT:
        return "sent";
    case NetworkInterface::TransmitResult::LINK_DOWN:
        return "link down";
    case NetworkInterface::TransmitResult::FULL:
        return "ring full";
    case NetworkInterface::TransmitResult::BAD_LENGTH:
        return "bad length";
    case NetworkInterface::TransmitResult::DRIVER_FAILED:
        return "driver failed";
    }

    return "unknown";
}
