// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "ring_interface.h"

#include <string.h>

#include <memory>
#include <utility>

#include "system_calls.h"

namespace
{
    using minimaltcpip::ethernet_frame;
    using minimaltcpip::mac_address;
    using minimaltcpip::milliseconds;
    using minimaltcpip::stack_time;

    //  Another client may have the rings until it is released, and a driver may be starting.

    constexpr milliseconds RETRY(100);

    //  The driver answers between two frames.  While this waits, so do the service's clients.

    constexpr uint64_t ATTACH_TIMEOUT_US = 200000;

    //  For the kernel to have replaced a driver it was asked to restart.

    constexpr milliseconds RESTART_TIME(1000);

    //  For the driver to hear that the service this one replaces has gone.

    constexpr milliseconds RESUME_TIME(1000);

    //  Without an event there is nothing to see.

    constexpr milliseconds IDLE_LOOK(3600000);

    constexpr uint32_t FRAMES_PER_SIGNAL = 8;
    constexpr uint32_t STATUS_READS = 1000;

    constexpr uint32_t MIN_MTU = 68;    //  IPv4's minimum
    constexpr uint32_t MAX_MTU = PACKET_RING_MAX_FRAME - minimaltcpip::ethernet_header::SIZE;

    bool MakesSense(const PacketRingStatus &status)
    {
        return (status.link_up <= 1) && (status.mtu >= MIN_MTU) && (status.mtu <= MAX_MTU);
    }
} // namespace

RingInterface::RingInterface(minstd::string_view name, const minimaltcpip::stack_platform &clock, uint32_t token, minstd::pmr::memory_resource &frames)
    : name_(name.data(), name.size()),
      clock_(clock),
      frames_(frames),
      token_(token)
{
}

int RingInterface::Connect(minstd::string_view channel)
{
    uint64_t data_size = 0;
    const int connected = sc_ChannelConnect(channel.data(), &channel_, &data_size);

    return ((connected == CHANNEL_SUCCESS) && (data_size < PACKET_RING_DATA_SIZE)) ? CHANNEL_NOT_PERMITTED : connected;
}

void RingInterface::Resume(const LinkState &link)
{
    link_up_ = link.link_up_;
    link_ups_ = link.link_ups_;
    drivers_link_ups_ = link.drivers_link_ups_;
    address_ = link.address_;
    mtu_ = link.mtu_;
    resume_by_ = clock_.now() + RESUME_TIME;
}

bool RingInterface::Look()
{
    const bool was_up = link_up_;
    const uint32_t link_ups = link_ups_;

    FollowDriver();

    if (!attached_ && (clock_.now() >= resume_by_))
    {
        link_up_ = false;
    }

    const bool changed = (link_up_ != was_up) || (link_ups_ != link_ups);

    if (changed && listener_)
    {
        listener_->get().activity();
    }

    return changed;
}

void RingInterface::FollowDriver()
{
    const stack_time now = clock_.now();
    const bool due = now >= look_at_;

    look_at_ = now + RETRY;

    if (!MapRings())
    {
        return;
    }

    const StatusResult status = ReadStatus();

    if (!status)
    {
        return;             //  a driver is writing it, or died doing so
    }

    if (attached_ && (status->token != token_))
    {
        Detach();
    }

    //  Its own token, unattached: a driver that broke the protocol, and that the kernel hasn't replaced yet.

    const bool served = attached_ || Served();

    if (!attached_ && served && ((status->token != token_) || due))
    {
        attached_ = Attach();
    }
    else if (attached_)
    {
        Take(*status);
    }

    if (attached_ || !served)
    {
        look_at_ = now + IDLE_LOOK;     //  a driver's first receive is an event
        resume_by_ = now;
    }
}

void RingInterface::Flush()
{
    if (unsignalled_ > 0)
    {
        unsignalled_ = 0;
        sc_ChannelNotify(channel_, CHANNEL_SERVER);
    }
}

minimaltcpip::network_interface::transmit_result RingInterface::transmit(const ethernet_frame &frame)
{
    if (!attached_ || !link_up_)
    {
        transmit_drops_++;
        return minstd::unexpected(transmit_result_code::LINK_DOWN);
    }

    switch (ring_.Transmit(frame))
    {
    case PacketRing::Result::SUCCESS:
        counters_.frames_sent_++;
        counters_.bytes_sent_ += frame.length();
        Trace(true, frame);

        if (++unsignalled_ >= FRAMES_PER_SIGNAL)
        {
            Flush();
        }

        return {};

    case PacketRing::Result::FULL:
        Flush();
        transmit_drops_++;
        return minstd::unexpected(transmit_result_code::FULL);

    case PacketRing::Result::BAD_LENGTH:
        return minstd::unexpected(transmit_result_code::BAD_LENGTH);

    default:
        DriverBrokeTheProtocol();
        transmit_drops_++;
        return minstd::unexpected(transmit_result_code::DRIVER_FAILED);
    }
}

minimaltcpip::network_interface::receive_result RingInterface::receive()
{
    if (!attached_ || (ring_.ReceiveWaiting() == 0))
    {
        return minstd::unexpected(receive_result_code::EMPTY);
    }

    void *memory = frames_.allocate(sizeof(ethernet_frame), alignof(ethernet_frame));

    if (memory == nullptr)
    {
        return minstd::unexpected(receive_result_code::NO_MEMORY);
    }

    minstd::unique_ptr<ethernet_frame> frame(new (memory) ethernet_frame(), frames_);

    if (ring_.Receive(*frame) != PacketRing::Result::SUCCESS)
    {
        DriverBrokeTheProtocol();
        return minstd::unexpected(receive_result_code::DRIVER_FAILED);
    }

    counters_.frames_received_++;
    counters_.bytes_received_ += frame->length();
    Trace(false, *frame);

    return minstd::move(frame);
}

bool RingInterface::start_trace()
{
    trace_.clear();
    tracing_ = true;

    return true;
}

minimaltcpip::network_interface::trace_result RingInterface::traced_frame(uint32_t index) const
{
    if (index >= trace_.size())
    {
        return minstd::unexpected(minstd::simple_success_or_failure::FAILURE);
    }

    return trace_[index];
}

void RingInterface::Trace(bool outbound, const ethernet_frame &frame)
{
    using minimaltcpip::ethernet_header;

    if (!tracing_ || (trace_.size() >= TRACE_FRAMES))
    {
        return;
    }

    const ethernet_header::parse_result header = ethernet_header::parse(frame);

    if (!header || ((header->ethertype() != ethernet_header::ETHERTYPE_ARP) && (header->ethertype() != ethernet_header::ETHERTYPE_IPV6) &&
                    ((header->ethertype() != ethernet_header::ETHERTYPE_IPV4) || is_group_address(header->destination()))))
    {
        return;
    }

    minimaltcpip::frame_trace entry;

    entry.outbound_ = outbound;
    entry.length_ = static_cast<uint16_t>(frame.length());
    entry.bytes_.append(frame.bytes().first(minimaltcpip::frame_trace::BYTES));
    trace_.push_back(entry);
}

bool RingInterface::MapRings()
{
    uint64_t data = 0;

    if ((data_ == nullptr) && (sc_ChannelMapRings(channel_, &data) == CHANNEL_SUCCESS))
    {
        data_ = reinterpret_cast<uint8_t *>(data);
    }

    return data_ != nullptr;
}

//  A failure if the driver was writing it all along.

RingInterface::StatusResult RingInterface::ReadStatus() const
{
    const uint8_t *shared = data_ + PACKET_RING_STATUS_OFFSET;
    const uint32_t *sequence = reinterpret_cast<const uint32_t *>(shared + offsetof(PacketRingStatus, sequence));

    for (uint32_t i = 0; i < STATUS_READS; i++)
    {
        const uint32_t before = __atomic_load_n(sequence, __ATOMIC_ACQUIRE);
        PacketRingStatus status;

        memcpy(&status, shared, sizeof(status));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        if (((before & 1) == 0) && (__atomic_load_n(sequence, __ATOMIC_RELAXED) == before))
        {
            return status;
        }
    }

    return minstd::unexpected(minstd::simple_success_or_failure::FAILURE);
}

//  A call to a channel that nobody serves would wait for a driver.

bool RingInterface::Served() const
{
    return sc_ChannelNotify(channel_, CHANNEL_SERVER) == CHANNEL_SUCCESS;
}

bool RingInterface::Attach()
{
    token_ = (token_ == UINT32_MAX) ? 1 : token_ + 1;

    const PacketRingAttachRequest request = {.kind = PACKET_RING_REQUEST_ATTACH, .token = token_};
    PacketRingAttachReply reply = {.result = -1};
    ChannelClientCall call = {};

    call.request = &request;
    call.request_length = sizeof(request);
    call.reply = &reply;
    call.reply_capacity = sizeof(reply);
    call.timeout_microseconds = ATTACH_TIMEOUT_US;

    if ((sc_ChannelCall(channel_, &call) != CHANNEL_SUCCESS) || (call.reply_length != sizeof(reply)) || (reply.result != 0))
    {
        return false;
    }

    const StatusResult status = ReadStatus();

    if (!status || (status->token != token_))
    {
        return false;
    }

    ring_.Attached(data_);
    unsignalled_ = 0;
    attached_ = true;
    Take(*status);

    return attached_;
}

void RingInterface::Detach()
{
    attached_ = false;
    link_up_ = false;
    unsignalled_ = 0;
}

void RingInterface::Take(const PacketRingStatus &status)
{
    if (!MakesSense(status))
    {
        DriverBrokeTheProtocol();
        return;
    }

    const bool up = status.link_up == 1;

    if (up && (!link_up_ || (status.link_ups != drivers_link_ups_)))
    {
        link_ups_++;
    }

    drivers_link_ups_ = status.link_ups;
    link_up_ = up;
    mtu_ = status.mtu;
    address_ = mac_address(status.mac);
}

//  Or so it seems: the positions of a driver that has replaced it, and that this hasn't looked at yet, make no sense either.

void RingInterface::DriverBrokeTheProtocol()
{
    const StatusResult status = ReadStatus();

    Detach();

    if (status && (status->token != token_))
    {
        look_at_ = clock_.now();
        return;
    }

    protocol_errors_++;
    sc_Write("network service: a NIC driver broke the ring protocol\n");
    sc_ServerRestart(channel_);
    look_at_ = clock_.now() + RESTART_TIME;
}
