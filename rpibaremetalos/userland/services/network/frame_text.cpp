// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "frame_text.h"

#include <format>

namespace
{
    using minimaltcpip::arp_packet;
    using minimaltcpip::ethernet_frame;
    using minimaltcpip::ethernet_header;
    using minimaltcpip::frame_trace;
    using minimaltcpip::icmp_message;
    using minimaltcpip::ipv4_header;
    using minimaltcpip::ipv6_header;
    using minimaltcpip::udp_datagram;
    using minstd::byte_view;

    //  The first bytes of an ICMP or UDP message, of either family.  'held' of the message's bytes were captured.

    void DescribeMessage(FrameText &text, byte_view payload, size_t held, uint8_t protocol, bool ipv6)
    {
        FrameText part;
        const uint8_t icmp = ipv6 ? ipv6_header::PROTOCOL_ICMPV6 : ipv4_header::PROTOCOL_ICMP;

        if ((protocol == icmp) && (held >= icmp_message::HEADER_SIZE))
        {
            const bool echo = ipv6 ? ((payload[0] == minimaltcpip::icmpv6::ECHO_REQUEST) || (payload[0] == minimaltcpip::icmpv6::ECHO_REPLY))
                                   : ((payload[0] == icmp_message::ECHO_REQUEST) || (payload[0] == icmp_message::ECHO_REPLY));

            text += minstd::format(part, ", {} type {} code {}", ipv6 ? "ICMPv6" : "ICMP", static_cast<uint32_t>(payload[0]), static_cast<uint32_t>(payload[1]));

            if (echo)
            {
                text += minstd::format(part, " id {:#x} seq {}", static_cast<uint32_t>(payload.be16(4)), static_cast<uint32_t>(payload.be16(6)));
            }
        }
        else if ((protocol == ipv4_header::PROTOCOL_UDP) && (held >= udp_datagram::HEADER_SIZE))
        {
            text += minstd::format(part, ", UDP {} > {}", static_cast<uint32_t>(payload.be16(0)), static_cast<uint32_t>(payload.be16(2)));
        }
        else
        {
            text += minstd::format(part, ", protocol {}", static_cast<uint32_t>(protocol));
        }
    }

    //  A packet as the stack would judge it, so a dropped one shows why.  The frame has its whole length, but only its first
    //      'captured' bytes are the packet's; the rest are zeros.

    void DescribeIpv4(FrameText &text, const ethernet_frame &frame, size_t captured)
    {
        FrameText part;
        const ipv4_header::parse_result header = ipv4_header::parse(frame);

        if (!header)
        {
            const byte_view data = frame.payload();

            text += minstd::format(part, "IPv4, malformed: {}; header", ipv4_header::to_string(header.error()));

            for (size_t i = 0; (i < ipv4_header::SIZE) && (ethernet_header::SIZE + i < captured); i++)
            {
                text += minstd::format(part, " {:02x}", static_cast<uint32_t>(data[i]));
            }

            return;
        }

        text += minstd::format(part, "IPv4 {} > {}, ttl {}, length {}", header->source().to_string(), header->destination().to_string(),
                               static_cast<uint32_t>(header->ttl()), header->total_length());

        if (header->is_fragment())
        {
            text += ", a fragment";
            return;
        }

        const size_t payload_offset = ethernet_header::SIZE + header->header_length();

        DescribeMessage(text, header->payload(), (captured > payload_offset) ? captured - payload_offset : 0, header->protocol(), false);
    }

    void DescribeIpv6(FrameText &text, const ethernet_frame &frame, size_t captured)
    {
        FrameText part;
        const ipv6_header::parse_result header = ipv6_header::parse(frame);

        if (!header)
        {
            text += minstd::format(part, "IPv6, malformed: {}", ipv6_header::to_string(header.error()));
            return;
        }

        text += minstd::format(part, "IPv6 {} > {}, hop limit {}, length {}", header->source().to_string(), header->destination().to_string(),
                               static_cast<uint32_t>(header->hop_limit()), header->bytes().length());

        const minstd::optional<minimaltcpip::ipv6_upper_layer> upper = header->upper_layer();

        if (!upper)
        {
            text += ", a fragment";
            return;
        }

        const size_t payload_offset = ethernet_header::SIZE + header->bytes().length() - upper->bytes_.length();

        DescribeMessage(text, upper->bytes_, (captured > payload_offset) ? captured - payload_offset : 0, upper->protocol_, true);
        text += upper->fragmented_ ? ", first fragment" : "";
    }

    void DescribeArp(FrameText &text, const ethernet_frame &frame)
    {
        FrameText part;
        const arp_packet::parse_result arp = arp_packet::parse(frame);

        if (!arp)
        {
            text += minstd::format(part, "ARP, malformed: {}", arp_packet::to_string(arp.error()));
        }
        else if (arp->operation() == arp_packet::REQUEST)
        {
            text += minstd::format(part, "ARP who has {}", arp->target_address().to_string());
        }
        else
        {
            text += minstd::format(part, "ARP reply, {} is at {}", arp->sender_address().to_string(), arp->sender_hardware().to_string());
        }
    }
} // namespace

FrameText DescribeFrame(const frame_trace &frame)
{
    const size_t captured = frame.bytes_.length();
    minstd::byte_buffer<ethernet_frame::CAPACITY> padded(frame.bytes_.view());

    padded.append_zeros(frame.length_ - captured);

    const ethernet_frame whole(padded.view());
    const ethernet_header::parse_result header = ethernet_header::parse(whole);
    FrameText text;
    FrameText part;

    if (!header)
    {
        text += minstd::format(part, "{} {} bytes: Ethernet, {}", frame.outbound_ ? "out" : "in ", static_cast<uint32_t>(frame.length_),
                               ethernet_header::to_string(header.error()));
        return text;
    }

    text += minstd::format(part, "{} {} > {}, {} bytes: ", frame.outbound_ ? "out" : "in ", header->source().to_string(),
                           header->destination().to_string(), static_cast<uint32_t>(frame.length_));

    switch (header->ethertype())
    {
    case ethernet_header::ETHERTYPE_IPV4:
        DescribeIpv4(text, whole, captured);
        break;
    case ethernet_header::ETHERTYPE_IPV6:
        DescribeIpv6(text, whole, captured);
        break;
    case ethernet_header::ETHERTYPE_ARP:
        DescribeArp(text, whole);
        break;
    default:
        text += minstd::format(part, "ethertype {:#06x}", static_cast<uint32_t>(header->ethertype()));
        break;
    }

    return text;
}
