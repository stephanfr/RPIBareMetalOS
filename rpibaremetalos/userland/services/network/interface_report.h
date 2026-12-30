// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <minimaltcpip.h>

#include "network.h"

//  What the stack knows of an interface, as the channel gives it (network.h).

uint32_t AddressStateOf(minimaltcpip::address_state state);
uint32_t AddressStateOf(const minimaltcpip::ipv6_addresses::entry &entry);

NetworkDhcp ReportOf(const minimaltcpip::dhcp_status &status);
NetworkIpv6Status ReportOf(const minimaltcpip::ipv6_status &status);
NetworkNeighbour ReportOf(const minimaltcpip::arp_cache::entry &entry);
NetworkNeighbour ReportOf(const minimaltcpip::neighbour_cache::entry &entry);
