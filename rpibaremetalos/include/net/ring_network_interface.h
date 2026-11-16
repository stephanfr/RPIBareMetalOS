// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "net/network_interface.h"
#include "net/packet_ring.h"
#include "services/driver_manager.h"
#include "synchronization.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/task_impl.h"

//  A network interface whose driver is an EL0 process serving a channel's packet rings (uapi/packet_ring.h).  The
//      link is down until the driver posts its status, and again from the moment its process is released.  A driver
//      that breaks the ring protocol is restarted, and counted in net.protocol_errors.

class RingNetworkInterface : public NetworkInterface, public task::ChannelListener
{
public:
    RingNetworkInterface(const char *name, ChannelId channel, DriverId driver);

    //  Once, at boot, after InitializeChannels() and before the driver starts.  Without 'listen' the channel's own
    //      listener must pass on the ring's posts (PACKET_RING_POST_*) and Released().

    void Attach(bool listen = true);

    const char *Name() const override
    {
        return name_;
    }

    MACAddress Address() const override;
    uint32_t MTU() const override;
    bool LinkUp() const override;

    TransmitResult Transmit(const uint8_t *frame, size_t length) override;
    bool Receive(uint8_t *frame, size_t capacity, size_t &length) override;
    bool WaitForActivity(minstd::chrono::microseconds timeout) override;
    void SetActivityListener(NetworkActivityListener *listener) override;
    InterfaceCounters Counters() const override;
    bool StartTrace() override;
    bool TracedFrame(uint32_t index, FrameTrace &frame) const override;

    //  Times the driver broke the protocol, since boot.

    uint32_t ProtocolErrors() const
    {
        return __atomic_load_n(&protocol_errors_, __ATOMIC_RELAXED);
    }

    void Posted(const uint8_t *message, size_t length) override;
    void Released() override;

private:
    static constexpr uint32_t TRACE_FRAMES = 32;

    const char *name_;
    const ChannelId channel_;
    const DriverId driver_;

    mutable SpinLock lock_;     //  with IRQs off; everything below
    PacketRing ring_;
    bool link_up_ = false;
    bool broken_ = false;       //  from a protocol error until the driver's process is released
    uint32_t mtu_ = 0;
    MACAddress address_;
    uint32_t protocol_errors_ = 0;
    InterfaceCounters counters_{};
    bool tracing_ = false;
    uint32_t traced_ = 0;
    FrameTrace trace_[TRACE_FRAMES];

    task::IODoorbell activity_;
    NetworkActivityListener *listener_ = nullptr; //  atomic

    bool Served() const;
    void Notify();
    bool MarkBroken();          //  under lock_; true the first time, when the caller restarts the driver after unlocking
    void Trace(bool outbound, const uint8_t *frame, size_t length); //  under lock_
};
