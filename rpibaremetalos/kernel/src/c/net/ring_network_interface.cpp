// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/ring_network_interface.h"

#include <string.h>

#include <memory>
#include <new>

#include <minimaltcpip.h>

#include "asm_utility.h"
#include "net/network.h"
#include "services/stats_db/kernel_statistic_ids.h"
#include "services/stats_db/system_stats.h"
#include "task/task_impl.h"

namespace
{
    using minimaltcpip::ethernet_frame;
    using minimaltcpip::ethernet_header;
    using minimaltcpip::frame_trace;
    using minimaltcpip::interface_counters;
    using minimaltcpip::mac_address;
    using minimaltcpip::network_activity_listener;
    using minimaltcpip::network_interface;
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

    minstd::optional<minstd::reference_wrapper<network_interface>> interfaces[minimaltcpip::network_stack_limits::MAX_NETWORK_INTERFACES];
    uint32_t interface_count = 0;
} // namespace

RingNetworkInterface::RingNetworkInterface(minstd::string_view name, ChannelId channel, DriverId driver, minstd::pmr::memory_resource &frame_resource)
    : name_(name.data(), name.size()),
      channel_(channel),
      driver_(driver),
      frame_resource_(frame_resource)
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

mac_address RingNetworkInterface::address() const
{
    Guard guard(lock_);

    return ip_address_;
}

minstd::optional<uint32_t> RingNetworkInterface::mtu() const
{
    Guard guard(lock_);

    return mtu_;
}

bool RingNetworkInterface::link_up() const
{
    Guard guard(lock_);

    return link_up_ && !broken_;
}

uint32_t RingNetworkInterface::link_ups() const
{
    Guard guard(lock_);

    return link_ups_;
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

network_interface::transmit_result RingNetworkInterface::transmit(const ethernet_frame &frame)
{
    PacketRing::Result result;
    bool restart = false;

    {
        Guard guard(lock_);

        if (broken_)
        {
            transmit_drops.Increment();
            return minstd::unexpected(transmit_result_code::DRIVER_FAILED);
        }

        if (!link_up_ || !Served())
        {
            transmit_drops.Increment();
            return minstd::unexpected(transmit_result_code::LINK_DOWN);
        }

        result = ring_.Transmit(frame);

        if (result == PacketRing::Result::SUCCESS)
        {
            counters_.frames_sent_++;
            counters_.bytes_sent_ += frame.length();
            Trace(true, frame);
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
        return {};

    case PacketRing::Result::FULL:
        transmit_drops.Increment();
        return minstd::unexpected(transmit_result_code::FULL);

    case PacketRing::Result::BAD_LENGTH:
        return minstd::unexpected(transmit_result_code::BAD_LENGTH);

    default:
        if (restart)
        {
            RestartDriver(driver_);
        }

        transmit_drops.Increment();
        return minstd::unexpected(transmit_result_code::DRIVER_FAILED);
    }
}

//  The frame is allocated with the lock released, so only once one is known to be waiting, and taken from the ring
//      only once it has somewhere to go.  The network task is the only caller, so a frame seen waiting is still there
//      unless the driver was released in between.

network_interface::receive_result RingNetworkInterface::receive()
{
    {
        Guard guard(lock_);

        if (broken_)
        {
            return minstd::unexpected(receive_result_code::DRIVER_FAILED);
        }

        if (!holds_rings_ || (ring_.ReceiveWaiting() == 0))
        {
            return minstd::unexpected(receive_result_code::EMPTY);
        }
    }

    void *memory = frame_resource_.allocate(sizeof(ethernet_frame), alignof(ethernet_frame));

    if (memory == nullptr)
    {
        return minstd::unexpected(receive_result_code::NO_MEMORY);
    }

    minstd::unique_ptr<ethernet_frame> frame(new (memory) ethernet_frame(), frame_resource_);
    PacketRing::Result result;
    bool restart = false;

    {
        Guard guard(lock_);

        if (broken_)
        {
            return minstd::unexpected(receive_result_code::DRIVER_FAILED);
        }

        result = holds_rings_ ? ring_.Receive(*frame) : PacketRing::Result::EMPTY;

        if (result == PacketRing::Result::SUCCESS)
        {
            counters_.frames_received_++;
            counters_.bytes_received_ += frame->length();
            Trace(false, *frame);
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

    switch (result)
    {
    case PacketRing::Result::SUCCESS:
        frames_received.Increment();
        return minstd::move(frame);

    case PacketRing::Result::EMPTY:
        return minstd::unexpected(receive_result_code::EMPTY);

    default:
        return minstd::unexpected(receive_result_code::DRIVER_FAILED);
    }
}

interface_counters RingNetworkInterface::counters() const
{
    Guard guard(lock_);

    return counters_;
}

bool RingNetworkInterface::start_trace()
{
    Guard guard(lock_);

    tracing_ = true;
    traced_ = 0;

    return true;
}

network_interface::trace_result RingNetworkInterface::traced_frame(uint32_t index) const
{
    Guard guard(lock_);

    if (index >= traced_)
    {
        return minstd::unexpected(minstd::simple_success_or_failure::FAILURE);
    }

    return trace_[index];
}

void RingNetworkInterface::Trace(bool outbound, const ethernet_frame &frame)
{
    if (!tracing_ || (traced_ >= TRACE_FRAMES))
    {
        return;
    }

    const ethernet_header::parse_result header = ethernet_header::parse(frame);

    if (!header || ((header->ethertype() != ethernet_header::ETHERTYPE_ARP) && (header->ethertype() != ethernet_header::ETHERTYPE_IPV6) &&
                    ((header->ethertype() != ethernet_header::ETHERTYPE_IPV4) || is_group_address(header->destination()))))
    {
        return;
    }

    frame_trace &entry = trace_[traced_++];

    entry.outbound_ = outbound;
    entry.length_ = static_cast<uint16_t>(frame.length());
    entry.bytes_.clear();
    entry.bytes_.append(frame.bytes().first(frame_trace::BYTES));
}

bool RingNetworkInterface::wait_for_activity(minstd::chrono::microseconds timeout)
{
    return activity_.Wait(task::WaitReason::DEVICE, timeout);
}

void RingNetworkInterface::set_activity_listener(network_activity_listener &listener)
{
    __atomic_store_n(&listener_, &listener, __ATOMIC_RELEASE);
    Notify();
}

void RingNetworkInterface::clear_activity_listener()
{
    __atomic_store_n(&listener_, nullptr, __ATOMIC_RELEASE);
    Notify();
}

void RingNetworkInterface::Notify()
{
    activity_.Ring();

    network_activity_listener *listener = __atomic_load_n(&listener_, __ATOMIC_ACQUIRE);

    if (listener != nullptr)
    {
        listener->activity();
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

            if ((post.link_up <= 1) && (post.mtu >= MIN_MTU) && (post.mtu <= PACKET_RING_MAX_FRAME - ethernet_header::SIZE))
            {
                //  A driver says its link is down before it gives the rings to a client.

                holds_rings_ = holds_rings_ && ((post.link_up == 1) || !RingsTaken(channel_));

                const bool up = (post.link_up == 1) && holds_rings_;

                link_ups_ += (up && !link_up_) ? 1 : 0;
                link_up_ = up;
                mtu_ = post.mtu;
                ip_address_ = mac_address(post.mac);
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

        holds_rings_ = !RingsTaken(channel_);

        if (holds_rings_)
        {
            ring_.Reset();
        }

        link_up_ = false;
        broken_ = false;
    }

    Notify();
}

bool RegisterNetworkInterface(network_interface &interface)
{
    if (interface_count >= minimaltcpip::network_stack_limits::MAX_NETWORK_INTERFACES)
    {
        return false;
    }

    interfaces[interface_count++] = minstd::reference_wrapper<network_interface>(interface);

    return true;
}

uint32_t NetworkInterfaceCount()
{
    return interface_count;
}

NetworkInterfaceResult GetNetworkInterface(uint32_t index)
{
    if (index >= interface_count)
    {
        return minstd::unexpected(NetworkResult::NO_SUCH_INTERFACE);
    }

    return interfaces[index]->get();
}

NetworkInterfaceResult FindNetworkInterface(minstd::string_view name)
{
    for (uint32_t i = 0; i < interface_count; i++)
    {
        network_interface &interface = interfaces[i]->get();

        if (minstd::string_view(interface.name()) == name)
        {
            return interface;
        }
    }

    return minstd::unexpected(NetworkResult::NO_SUCH_INTERFACE);
}
