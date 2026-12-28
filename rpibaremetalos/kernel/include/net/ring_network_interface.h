// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <fixed_string>
#include <memory_resource>
#include <optional>
#include <string_view>

#include <minimaltcpip.h>

#include "net/packet_ring.h"
#include "services/driver_manager.h"
#include "synchronization.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/task_impl.h"

//  A network interface whose driver is an EL0 process serving a channel's packet rings (uapi/packet_ring.h).  The
//      link is down until the driver posts its status, and again from the moment its process is released.  A driver
//      that breaks the ring protocol is restarted, and counted in net.protocol_errors.  Each frame received is
//      allocated from 'frame_resource' and freed there when its caller lets it go.

class RingNetworkInterface : public minimaltcpip::network_interface, public task::ChannelListener
{
public:
    RingNetworkInterface(minstd::string_view name, ChannelId channel, DriverId driver, minstd::pmr::memory_resource &frame_resource);

    //  Once, at boot, after InitializeChannels() and before the driver starts.  Without 'listen' the channel's own
    //      listener must pass on the ring's posts (PACKET_RING_POST_*) and Released().

    void Attach(bool listen = true);

    const minstd::string &name() const override
    {
        return name_;
    }

    minimaltcpip::mac_address address() const override;
    minstd::optional<uint32_t> mtu() const override;
    bool link_up() const override;
    uint32_t link_ups() const override;

    transmit_result transmit(const minimaltcpip::ethernet_frame &frame) override;
    receive_result receive() override;
    bool wait_for_activity(minstd::chrono::microseconds timeout) override;
    void set_activity_listener(minimaltcpip::network_activity_listener &listener) override;
    void clear_activity_listener() override;
    minimaltcpip::interface_counters counters() const override;
    bool start_trace() override;
    trace_result traced_frame(uint32_t index) const override;

    //  Times the driver broke the protocol, since boot.

    uint32_t ProtocolErrors() const
    {
        return __atomic_load_n(&protocol_errors_, __ATOMIC_RELAXED);
    }

    void Posted(const uint8_t *message, size_t length) override;
    void Released() override;

private:
    static constexpr uint32_t TRACE_FRAMES = 32;
    static constexpr size_t MAX_NAME_LENGTH = 15;

    const minstd::fixed_string<MAX_NAME_LENGTH> name_;
    const ChannelId channel_;
    const DriverId driver_;
    minstd::pmr::memory_resource &frame_resource_;

    mutable SpinLock lock_;     //  with IRQs off; everything below
    PacketRing ring_;
    bool link_up_ = false;
    uint32_t link_ups_ = 0;
    bool broken_ = false;       //  from a protocol error until the driver's process is released
    bool holds_rings_ = true;   //  until a client attaches to them, then not before the driver is next released
    minstd::optional<uint32_t> mtu_;
    minimaltcpip::mac_address ip_address_;
    uint32_t protocol_errors_ = 0;
    minimaltcpip::interface_counters counters_{};
    bool tracing_ = false;
    uint32_t traced_ = 0;
    minimaltcpip::frame_trace trace_[TRACE_FRAMES];

    task::IODoorbell activity_;
    minimaltcpip::network_activity_listener *listener_ = nullptr; //  atomic, so an ISR can read it: null when cleared

    bool Served() const;
    void Notify();
    bool MarkBroken();          //  under lock_; true the first time, when the caller restarts the driver after unlocking
    void Trace(bool outbound, const minimaltcpip::ethernet_frame &frame); //  under lock_
};
