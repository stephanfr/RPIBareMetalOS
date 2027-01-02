// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What a client of the network service may ask for, by the attributes of network.h.  Pure.

#include <stdint.h>

#include "client_scopes.h"
#include "network.h"

struct NetworkRights
{
    static bool Understands(const ScopeAttribute &attribute)
    {
        return attribute.Is(NETWORK_SCOPE_CONNECT, PROGRAM_VALUE_NONE) || attribute.Is(NETWORK_SCOPE_LISTEN_TCP, PROGRAM_VALUE_NUMBER) ||
               attribute.Is(NETWORK_SCOPE_LISTEN_ANY, PROGRAM_VALUE_NONE) || attribute.Is(NETWORK_SCOPE_UDP, PROGRAM_VALUE_NONE) ||
               attribute.Is(NETWORK_SCOPE_LOOKUP, PROGRAM_VALUE_NONE) || attribute.Is(NETWORK_SCOPE_PING, PROGRAM_VALUE_NONE) ||
               attribute.Is(NETWORK_SCOPE_STATUS, PROGRAM_VALUE_NONE) || attribute.Is(NETWORK_SCOPE_CONNECTIONS, PROGRAM_VALUE_NUMBER);
    }
};

struct NetworkUse
{
    uint32_t operation_;            //  one that needs no handle, or NETWORK_ACCEPT
    uint32_t port_ = 0;             //  of NETWORK_LISTEN, or the listener's of NETWORK_ACCEPT
    uint32_t connections_ = 0;      //  that the client would have, if this is to make one
};

//  NETWORK_SUCCESS, NETWORK_NOT_PERMITTED, or NETWORK_NO_ROOM if only the number of connections is against it.

inline int32_t CheckNetworkUse(const ClientScopes &client, const NetworkUse &use)
{
    bool but_for_connections = false;

    const bool allowed = client.AnyLine([&](const ScopeLine &line)
                                        {
                                            bool permitted = false;
                                            uint64_t most = UINT64_MAX;

                                            line.ForEach([&](const ScopeAttribute &attribute)
                                                         {
                                                             if (attribute.Is(NETWORK_SCOPE_CONNECTIONS))
                                                             {
                                                                 most = (attribute.number_ < most) ? attribute.number_ : most;
                                                                 return;
                                                             }

                                                             switch (use.operation_)
                                                             {
                                                             case NETWORK_CONNECT:
                                                                 permitted = permitted || attribute.Is(NETWORK_SCOPE_CONNECT);
                                                                 break;
                                                             case NETWORK_LISTEN:
                                                             case NETWORK_ACCEPT:
                                                                 permitted = permitted || attribute.Is(NETWORK_SCOPE_LISTEN_ANY) ||
                                                                             (attribute.Is(NETWORK_SCOPE_LISTEN_TCP) && (attribute.number_ == use.port_));
                                                                 break;
                                                             case NETWORK_OPEN_UDP:
                                                                 permitted = permitted || attribute.Is(NETWORK_SCOPE_UDP);
                                                                 break;
                                                             case NETWORK_LOOKUP:
                                                                 permitted = permitted || attribute.Is(NETWORK_SCOPE_LOOKUP);
                                                                 break;
                                                             case NETWORK_PING:
                                                                 permitted = permitted || attribute.Is(NETWORK_SCOPE_PING);
                                                                 break;
                                                             case NETWORK_INTERFACE:
                                                             case NETWORK_DHCP:
                                                             case NETWORK_IPV6_STATUS:
                                                             case NETWORK_NEIGHBOURS:
                                                             case NETWORK_COUNTERS:
                                                                 permitted = permitted || attribute.Is(NETWORK_SCOPE_STATUS);
                                                                 break;
                                                             default:
                                                                 break;
                                                             }
                                                         });

                                            but_for_connections = but_for_connections || permitted;

                                            return permitted && (use.connections_ <= most);
                                        });

    return allowed ? NETWORK_SUCCESS : but_for_connections ? NETWORK_NO_ROOM : NETWORK_NOT_PERMITTED;
}
