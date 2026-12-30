// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <string_view>

#include <minimaltcpip.h>

#include "net/network_calls.h"
#include "network.h"

//  What an interface is to do.  The kernel is asked (management.h), which keeps it for each network service that starts after this
//      one.  With NO_SERVICE the settings are kept, for when there is one.
//
//  Turning off a family that is off gives NOT_CONFIGURED.

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const NetworkConfiguration &configuration);
NetworkResult ConfigureNetworkInterface(minstd::string_view name, const minimaltcpip::network_stack::configuration &configuration);

NetworkResult StartDhcp(minstd::string_view name);
NetworkResult StartIpv6(minstd::string_view name, const minimaltcpip::ipv6_settings &settings);
NetworkResult StopIpv6(minstd::string_view name);

//  Both families.  Waits until a DHCP lease has been given back.

NetworkResult DeconfigureNetworkInterface(minstd::string_view name);

//  Keeps the interface's next frames, for INSPECT_TRACED_FRAMES.

NetworkResult StartTrace(minstd::string_view name);
