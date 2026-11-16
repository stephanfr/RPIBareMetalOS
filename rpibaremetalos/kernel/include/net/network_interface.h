// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <chrono>

#include "utility/mac_address.h"

//  Told when an interface has frames or its link changed.  May be called from any task with a spinlock held: it
//      only wakes its consumer.

class NetworkActivityListener
{
public:
    virtual void Activity() = 0;

protected:
    ~NetworkActivityListener() = default;
};

//  A frame an interface carried, cut to its first BYTES bytes, for `net trace`.

struct FrameTrace
{
    static constexpr size_t BYTES = 96;

    bool outbound;
    uint16_t length;            //  the whole frame's
    uint8_t bytes[BYTES];
};

//  Since boot: the frames an interface's driver took and gave, and their bytes.

struct InterfaceCounters
{
    uint64_t frames_received;
    uint64_t bytes_received;
    uint64_t frames_sent;
    uint64_t bytes_sent;
};

//  A network interface: Ethernet frames in and out of one link.  Transmit may be called from any task; Receive and
//      WaitForActivity belong to one task, the interface's consumer: the network stack while the interface is
//      configured, else a test.

class NetworkInterface
{
public:
    typedef enum class TransmitResult : uint32_t
    {
        SENT = 0,
        LINK_DOWN,  //  also while no driver serves the interface
        FULL,       //  dropped: the driver isn't keeping up
        BAD_LENGTH,
        DRIVER_FAILED, //  the driver broke the protocol and is restarting
    } TransmitResult;

    virtual const char *Name() const = 0;
    virtual MACAddress Address() const = 0;
    virtual uint32_t MTU() const = 0;
    virtual bool LinkUp() const = 0;

    //  A frame without its FCS: destination, source, ethertype, payload.

    virtual TransmitResult Transmit(const uint8_t *frame, size_t length) = 0;

    //  The next frame received, into 'frame'; false when there is none.  'capacity' must hold the largest frame.

    virtual bool Receive(uint8_t *frame, size_t capacity, size_t &length) = 0;

    //  Until frames arrive, the link changes, or 'timeout' passes.  False on the timeout.

    virtual bool WaitForActivity(minstd::chrono::microseconds timeout) = 0;

    //  Also told of activity, until set to null.

    virtual void SetActivityListener(NetworkActivityListener *listener) = 0;

    virtual InterfaceCounters Counters() const
    {
        return InterfaceCounters{};
    }

    //  Captures the ARP and unicast IPv4 frames that follow, both ways, until a fixed number are held.  Starting
    //      again drops the frames held.  False where the interface can't trace.

    virtual bool StartTrace()
    {
        return false;
    }

    //  The 'index'th frame captured, oldest first; false past the last.

    virtual bool TracedFrame(uint32_t, FrameTrace &) const
    {
        return false;
    }

protected:
    ~NetworkInterface() = default;
};

//  The kernel's interfaces, registered at boot and kept for good.

constexpr uint32_t MAX_NETWORK_INTERFACES = 4;

bool RegisterNetworkInterface(NetworkInterface &interface);
uint32_t NetworkInterfaceCount();
NetworkInterface *GetNetworkInterface(uint32_t index);
NetworkInterface *FindNetworkInterface(const char *name);

const char *ToString(NetworkInterface::TransmitResult result);
