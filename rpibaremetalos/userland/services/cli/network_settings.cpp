// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "network_settings.h"

#include <string.h>

#include "events.h"
#include "management.h"
#include "net/address_conversion.h"
#include "system_calls.h"

namespace
{
    using minimaltcpip::network_stack;
    using minstd::chrono::milliseconds;

    constexpr milliseconds RELEASE_TIMEOUT = network_stack::MAX_RELEASE_WAIT + milliseconds(1000);
    constexpr uint64_t RELEASE_POLL_US = 20000;

    NetworkResult ResultOf(int managed)
    {
        switch (managed)
        {
        case MANAGEMENT_SUCCESS:
            return NetworkResult::SUCCESS;
        case MANAGEMENT_NOT_RUNNING:
            return NetworkResult::NO_SERVICE;
        case MANAGEMENT_NOT_FOUND:
            return NetworkResult::NOT_CONFIGURED;
        case MANAGEMENT_NO_MEMORY:
            return NetworkResult::NO_MEMORY;
        default:
            return (managed > 0) ? static_cast<NetworkResult>(-managed) : NetworkResult::NOT_PERMITTED;
        }
    }

    NetworkResult Manage(uint32_t operation, minstd::string_view interface, const NetworkConfiguration &configuration = {})
    {
        ManagementNetwork request = {.interface_ = {}, .configuration_ = configuration};

        if (interface.length() >= sizeof(request.interface_))
        {
            return NetworkResult::NO_SUCH_INTERFACE;
        }

        memcpy(request.interface_, interface.data(), interface.length());

        return ResultOf(sc_Manage(operation, &request, sizeof(request)));
    }
} // namespace

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const NetworkConfiguration &configuration)
{
    return Manage(MANAGEMENT_CONFIGURE_NETWORK, name, configuration);
}

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const network_stack::configuration &configuration)
{
    return ConfigureNetworkInterface(name, ConfigurationOf(configuration));
}

NetworkResult StartDhcp(minstd::string_view name)
{
    return ConfigureNetworkInterface(name, {.family = NETWORK_IPV4, .mode = NETWORK_AUTOMATIC});
}

NetworkResult StartIpv6(minstd::string_view name, const minimaltcpip::ipv6_settings &settings)
{
    return ConfigureNetworkInterface(name, ConfigurationOf(settings));
}

NetworkResult StopIpv6(minstd::string_view name)
{
    return ConfigureNetworkInterface(name, {.family = NETWORK_IPV6, .mode = NETWORK_OFF});
}

//  A DHCP lease goes back in the background, so this waits for it.

NetworkResult DeconfigureNetworkInterface(minstd::string_view name)
{
    const NetworkResult ipv4 = ConfigureNetworkInterface(name, {.family = NETWORK_IPV4, .mode = NETWORK_OFF});
    const NetworkResult ipv6 = StopIpv6(name);
    const int64_t deadline = NetworkNow() + RELEASE_TIMEOUT.count();

    while ((ipv4 == NetworkResult::SUCCESS) && (NetworkNow() < deadline))
    {
        const NetworkValue<NetworkInterface> now = GetNetworkInterface(name);

        if (!now || (now->ipv4_mode == NETWORK_OFF))
        {
            break;
        }

        AwaitEvent(RELEASE_POLL_US);
    }

    if (ipv4 == NetworkResult::NOT_CONFIGURED)
    {
        return ipv6;
    }

    return ((ipv4 == NetworkResult::SUCCESS) && (ipv6 != NetworkResult::NOT_CONFIGURED)) ? ipv6 : ipv4;
}

NetworkResult StartTrace(minstd::string_view name)
{
    return Manage(MANAGEMENT_TRACE_NETWORK, name);
}
