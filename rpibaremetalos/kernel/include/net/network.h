// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <fixed_string>
#include <inplace_vector>
#include <string_view>

#include <minimaltcpip.h>

#include "net/network_calls.h"
#include "uapi/network.h"

//  What the network service does for the kernel alone: configure interfaces and trace their frames.  With net/network_calls.h these
//      are the kernel's network.  They wait for the service, so they are for tasks that can block, and not for the driver manager's,
//      which restarts it.
//
//  What an interface is told to do is kept here, and a service that starts anew is told it again.

//  Once, at boot, after InitializeNetworkClient().

void InitializeNetwork();

//  Once, after the task manager is running: the task that tells a new service each interface's settings.

bool StartNetworkTask();

//  The test NIC's interface: its driver runs only while a test wants it.

constexpr minstd::string_view TEST_NIC_INTERFACE_NAME("tnic0");

//  The WiFi chip's, on boards that have one.  Its link is up while a network is joined.

constexpr minstd::string_view WIFI_INTERFACE_NAME("wlan0");

//  The names of the board's interfaces.

minstd::inplace_vector<minstd::string_view, 2> NetworkInterfaceNames();

//  Keeps the interface's next ARP, unicast IPv4 and IPv6 frames, up to a limit of the service's.

NetworkResult StartTrace(minstd::string_view name);

//  The service's description of one, from 0; NOT_FOUND past the last.

using TraceText = minstd::fixed_string<320>;

NetworkValue<TraceText> GetTracedFrame(minstd::string_view name, uint32_t index);

//  The address is used once ARP finds no other host on it, which GetNetworkInterface() tells.  A configuration that is refused
//      leaves the old one in place.
//
//  With NO_SERVICE the settings are kept, for when there is one.
//
//  NETWORK_OFF gives NOT_CONFIGURED if the family is off already.  A DHCP lease goes back after the call: the interface's ipv4_mode
//      is NETWORK_OFF once it has, and NETWORK_BUSY refuses what comes before.

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const NetworkConfiguration &configuration);
NetworkResult ConfigureNetworkInterface(minstd::string_view name, const minimaltcpip::network_stack::configuration &configuration);

NetworkResult StartDhcp(minstd::string_view name);

//  IPv6 on the interface, in place of any it had; IPv4 is left as it is.  Without an identifier secret, here or above, addresses are made from
//      one hashed from the board's serial number and the interface's MAC, so a board keeps its addresses on a network across
//      restarts, and the addresses tell nothing of the MAC.

NetworkResult StartIpv6(minstd::string_view name, const minimaltcpip::ipv6_settings &settings);

//  Sends a DHCPv6 RELEASE if there is a lease.

NetworkResult StopIpv6(minstd::string_view name);

//  Both families.  Waits until a DHCP lease has been given back, which takes until ARP has found the server.

NetworkResult DeconfigureNetworkInterface(minstd::string_view name);

//  Whether the interface has settings for IPv4.

bool NetworkInterfaceConfigured(minstd::string_view name);
