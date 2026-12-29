// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <basic_string>
#include <inplace_vector>
#include <optional>
#include <string_view>

#include <minimaltcpip.h>

#include "packet_ring_client.h"

//  A NIC driver's packet rings (packet_ring.h) as an interface of the stack's.
//
//  It attaches to the driver, and again to each that replaces it.  The program calls Look() when LookDue(), and Flush()
//      before it waits.  Until the first Look() the link is down, unless it resumes another's.

class RingInterface final : public minimaltcpip::network_interface
{
public:
    //  What the stack was told of the link, for the interface that goes on in a swap's new service.

    struct LinkState
    {
        bool link_up_ = false;
        uint32_t link_ups_ = 0;
        uint32_t drivers_link_ups_ = 0;
        minimaltcpip::mac_address address_;
        minstd::optional<uint32_t> mtu_;

        template <typename Archive, typename Self>
        static void transfer(Archive &archive, Self &self)
        {
            archive(self.link_up_, self.link_ups_, self.drivers_link_ups_, self.address_, self.mtu_);
        }
    };

    //  Received frames come from 'frames'.  'token' starts the numbers it attaches with: one that another client is unlikely
    //      to have used.

    RingInterface(minstd::string_view name, const minimaltcpip::stack_platform &clock, uint32_t token, minstd::pmr::memory_resource &frames);

    //  Becomes a client of the NIC's channel, a literal's name.  False if the kernel refuses it.

    bool Connect(minstd::string_view channel);

    LinkState Link() const
    {
        return LinkState{.link_up_ = link_up_, .link_ups_ = link_ups_, .drivers_link_ups_ = drivers_link_ups_, .address_ = address_, .mtu_ = mtu_};
    }

    //  Before the first Look().  A link that was up stays up, unless attaching to the driver takes too long or shows otherwise.

    void Resume(const LinkState &link);

    //  True if the link changed.

    bool Look();

    //  'events' are those sc_EventWait() gave.

    bool LookDue(uint64_t events) const
    {
        return ((events & CHANNEL_EVENT_BIT(channel_)) != 0) || (clock_.now() >= look_at_);
    }

    //  When it is due with no event.

    minimaltcpip::stack_time LookAt() const
    {
        return look_at_;
    }

    //  Signals the driver if it has frames it wasn't told of.

    void Flush();

    const minstd::string &name() const override
    {
        return name_;
    }

    minimaltcpip::mac_address address() const override
    {
        return address_;
    }

    minstd::optional<uint32_t> mtu() const override
    {
        return mtu_;
    }

    bool link_up() const override
    {
        return link_up_;
    }

    uint32_t link_ups() const override
    {
        return link_ups_;
    }

    minimaltcpip::interface_counters counters() const override
    {
        return counters_;
    }

    //  Frames not sent because the link was down, the ring full or the driver broken.

    uint64_t TransmitDrops() const
    {
        return transmit_drops_;
    }

    //  How often a driver was restarted for breaking the ring protocol.

    uint64_t ProtocolErrors() const
    {
        return protocol_errors_;
    }

    transmit_result transmit(const minimaltcpip::ethernet_frame &frame) override;
    receive_result receive() override;

    //  ARP, unicast IPv4 and IPv6 frames, both ways, until TRACE_FRAMES are held.

    bool start_trace() override;
    trace_result traced_frame(uint32_t index) const override;

    //  The program waits, in its channel's receive.

    bool wait_for_activity(minstd::chrono::microseconds) override
    {
        return false;
    }

    void set_activity_listener(minimaltcpip::network_activity_listener &listener) override
    {
        listener_ = minstd::reference_wrapper<minimaltcpip::network_activity_listener>(listener);
    }

    void clear_activity_listener() override
    {
        listener_.reset();
    }

private:
    using StatusResult = minstd::value_result<minstd::simple_success_or_failure, PacketRingStatus>;

    minstd::fixed_string<16> name_;
    const minimaltcpip::stack_platform &clock_;
    minstd::pmr::memory_resource &frames_;
    minstd::optional<minstd::reference_wrapper<minimaltcpip::network_activity_listener>> listener_;

    uint32_t channel_ = 0;
    uint8_t *data_ = nullptr;       //  the channel's data area, of which only the rings and the status are mapped
    uint32_t token_;
    bool attached_ = false;
    minimaltcpip::stack_time look_at_;
    minimaltcpip::stack_time resume_by_;

    PacketRing ring_;
    uint32_t unsignalled_ = 0;

    minimaltcpip::mac_address address_;
    minstd::optional<uint32_t> mtu_;
    bool link_up_ = false;
    uint32_t link_ups_ = 0;
    uint32_t drivers_link_ups_ = 0;
    minimaltcpip::interface_counters counters_ = {};
    uint64_t transmit_drops_ = 0;
    uint64_t protocol_errors_ = 0;

    static constexpr uint32_t TRACE_FRAMES = 32;

    minstd::inplace_vector<minimaltcpip::frame_trace, TRACE_FRAMES> trace_;
    bool tracing_ = false;

    void Trace(bool outbound, const minimaltcpip::ethernet_frame &frame);
    bool MapRings();
    StatusResult ReadStatus() const;
    bool Served() const;
    void FollowDriver();
    bool Attach();
    void Detach();
    void Take(const PacketRingStatus &status);
    void DriverBrokeTheProtocol();
};
