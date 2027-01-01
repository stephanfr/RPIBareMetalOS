// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "net/network.h"

#include <array>

#include <chacha20.h>

#include "devices/log.h"
#include "devices/wifi_chip.h"
#include "net/address_conversion.h"
#include "net/network_client.h"
#include "platform/platform_info.h"
#include "task/channels.h"
#include "task/mutex.h"
#include "task/runnable.h"
#include "task/task_impl.h"

namespace
{
    using minimaltcpip::network_stack;
    using minstd::byte_region;
    using minstd::byte_view;
    using minstd::chrono::milliseconds;

    //  Beyond the time the service gives it: the answer has to come back too.

    constexpr milliseconds ANSWER_TIME(1000);

    //  What an interface was told to do, as the service was told it.

    struct Settings
    {
        minstd::optional<NetworkConfiguration> ipv4_;
        minstd::optional<NetworkConfiguration> ipv6_;
    };

    struct Interface
    {
        minstd::string_view name_;
        uint32_t number_;               //  the service's
        Settings settings_;
    };

    //  In the order of the service's NETWORK_ARGUMENT_* bits, and WiFi last, as not every board has it.

#ifdef WITH_TESTS
    constexpr uint32_t WIFI_INTERFACE_NUMBER = 2;
#else
    constexpr uint32_t WIFI_INTERFACE_NUMBER = 1;
#endif

    Interface interfaces[] = {
#ifdef WITH_TESTS
        {.name_ = TEST_NIC_INTERFACE_NAME, .number_ = 1, .settings_ = {}},
#endif
        {.name_ = WIFI_INTERFACE_NAME, .number_ = WIFI_INTERFACE_NUMBER, .settings_ = {}},
    };

    static_assert(sizeof(interfaces) / sizeof(interfaces[0]) == WIFI_INTERFACE_NUMBER);

    uint32_t interface_count = WIFI_INTERFACE_NUMBER - 1;

    //  Held across the calls that configure, so that a new service is told of one thing at a time.

    task::Mutex settings_lock;
    uint32_t service_told = 0;          //  the process that has the settings

    using InterfaceResult = minstd::reference_result<NetworkResult, Interface>;

    InterfaceResult FindInterface(minstd::string_view name)
    {
        for (uint32_t i = 0; i < interface_count; i++)
        {
            if (interfaces[i].name_ == name)
            {
                return interfaces[i];
            }
        }

        return minstd::unexpected(NetworkResult::NO_SUCH_INTERFACE);
    }

    template <typename Report>
    byte_view BytesOf(const Report &report)
    {
        return byte_view(reinterpret_cast<const uint8_t *>(&report), sizeof(report));
    }

    NetworkResult Tell(const Interface &interface, const NetworkConfiguration &configuration)
    {
        return ResultOf(AskNetwork({.operation = NETWORK_CONFIGURE, .interface = interface.number_}, BytesOf(configuration)));
    }

    //  Under settings_lock.  Nothing if this service has them.

    void TellNewService()
    {
        const uint32_t service = GetChannel(ChannelId::NETWORK).Server();

        if ((service == 0) || (service == service_told))
        {
            return;
        }

        service_told = service;

        for (uint32_t i = 0; i < interface_count; i++)
        {
            const Interface &interface = interfaces[i];

            for (const minstd::optional<NetworkConfiguration> &kept : {interface.settings_.ipv4_, interface.settings_.ipv6_})
            {
                const NetworkResult result = kept ? Tell(interface, *kept) : NetworkResult::SUCCESS;

                if (result != NetworkResult::SUCCESS)
                {
                    LogWarning("Network: %s could not be configured again: %s\n", interface.name_.data(), ToString(result).data());
                }
            }
        }
    }

    class NetworkTask : public Runnable
    {
    public:
        void Run() override
        {
            uint32_t service = 0;

            for (;;)
            {
                service = AwaitNewNetworkService(service);

                LockGuard locked(settings_lock);

                TellNewService();
            }
        }
    };

    NetworkTask network_task;

    //  The interface's MAC hashed with the board's serial number as the key: as hidden as the serial number, which
    //      nothing sends.

    minimaltcpip::stack_key::bytes_type IdentifierSecret(byte_view mac)
    {
        const uint64_t serial = GetPlatformInfo().GetBoardSerialNumber();
        minimalcrypto::chacha20_key::array_type key = {};
        minimalcrypto::chacha20_nonce::array_type nonce = {};
        minimaltcpip::stack_key::bytes_type secret = {};

        for (size_t i = 0; i < sizeof(serial); i++)
        {
            key[i] = static_cast<uint8_t>(serial >> (8 * i));
        }

        //  The address fills the block counter, then the nonce.

        byte_region(nonce).put(mac.subview(sizeof(uint32_t)));

        minimalcrypto::chacha20(minimalcrypto::chacha20_key(key), minimalcrypto::chacha20_nonce(nonce), mac.le32(0)).apply(byte_region(secret));

        return secret;
    }

    bool AllZero(byte_view bytes)
    {
        for (size_t i = 0; i < bytes.length(); i++)
        {
            if (bytes[i] != 0)
            {
                return false;
            }
        }

        return true;
    }
} // namespace

void InitializeNetwork()
{
    interface_count = WiFiPresent() ? WIFI_INTERFACE_NUMBER : WIFI_INTERFACE_NUMBER - 1;
}

bool StartNetworkTask()
{
    if (task::GetTaskManager().ForkKernelTask(&network_task, task::TaskDefinition{"network"}).Failed())
    {
        LogError("The network task could not be started\n");
        return false;
    }

    return true;
}

NetworkValue<uint32_t> NetworkInterfaceNumber(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return minstd::unexpected(interface.result_code());
    }

    return interface->number_;
}

minstd::inplace_vector<minstd::string_view, 2> NetworkInterfaceNames()
{
    minstd::inplace_vector<minstd::string_view, 2> names;

    for (uint32_t i = 0; i < interface_count; i++)
    {
        names.push_back(interfaces[i].name_);
    }

    return names;
}

NetworkResult StartTrace(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    return interface ? ResultOf(AskNetwork({.operation = NETWORK_TRACE, .interface = interface->number_})) : interface.result_code();
}

NetworkValue<TraceText> GetTracedFrame(minstd::string_view name, uint32_t index)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return minstd::unexpected(interface.result_code());
    }

    minstd::array<uint8_t, 320> bytes;
    const NetworkAnswer answer =
        AskNetwork({.operation = NETWORK_TRACED, .interface = interface->number_, .sequence = index}, {}, byte_region(bytes));

    if (!answer.Gave(NETWORK_SUCCESS))
    {
        return minstd::unexpected(ResultOf(answer));
    }

    TraceText text;

    for (size_t i = 0; i < answer.reply_.length; i++)
    {
        text.push_back(((bytes[i] >= ' ') && (bytes[i] < 0x7F)) ? static_cast<char>(bytes[i]) : '.');
    }

    return text;
}

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const NetworkConfiguration &configuration)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return interface.result_code();
    }

    const bool ipv6 = configuration.family == NETWORK_IPV6;

    if ((!ipv6 && (configuration.family != NETWORK_IPV4)) || (configuration.mode > NETWORK_AUTOMATIC))
    {
        return NetworkResult::BAD_REQUEST;
    }

    NetworkConfiguration wanted = configuration;

    if (ipv6 && (wanted.mode != NETWORK_OFF) && AllZero(byte_view(wanted.identifier_secret)))
    {
        if (const NetworkValue<NetworkInterface> report = GetNetworkInterface(interface->number_); report)
        {
            byte_region(wanted.identifier_secret).put(byte_view(IdentifierSecret(byte_view(report->mac))));
        }
    }

    LockGuard locked(settings_lock);
    minstd::optional<NetworkConfiguration> &kept = ipv6 ? interface->settings_.ipv6_ : interface->settings_.ipv4_;

    TellNewService();

    if (wanted.mode == NETWORK_OFF)
    {
        if (!kept)
        {
            return NetworkResult::NOT_CONFIGURED;
        }

        kept.reset();

        return Tell(*interface, wanted);
    }

    const NetworkResult result = Tell(*interface, wanted);

    if ((result == NetworkResult::SUCCESS) || (result == NetworkResult::NO_SERVICE))
    {
        kept = wanted;
    }

    return result;
}

NetworkResult ConfigureNetworkInterface(minstd::string_view name, const network_stack::configuration &configuration)
{
    return ConfigureNetworkInterface(name, ConfigurationOf(configuration));
}

NetworkResult StartDhcp(minstd::string_view name)
{
    return ConfigureNetworkInterface(name, {.family = NETWORK_IPV4, .mode = NETWORK_AUTOMATIC});
}

NetworkResult DeconfigureNetworkInterface(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    if (!interface)
    {
        return interface.result_code();
    }

    LockGuard locked(settings_lock);
    const Settings settings = interface->settings_;

    if (!settings.ipv4_ && !settings.ipv6_)
    {
        return NetworkResult::NOT_CONFIGURED;
    }

    interface->settings_ = {};

    NetworkResult result = NetworkResult::SUCCESS;

    if (settings.ipv4_)
    {
        result = Tell(*interface, {.family = NETWORK_IPV4, .mode = NETWORK_OFF});

        const auto released = [&]()
        {
            const NetworkValue<NetworkInterface> now = GetNetworkInterface(name);

            return !now || (now->ipv4_mode == NETWORK_OFF);
        };

        (void)AwaitNetworkUntil(network_stack::MAX_RELEASE_WAIT + ANSWER_TIME, released);
    }

    if (settings.ipv6_)
    {
        const NetworkResult stopped = Tell(*interface, {.family = NETWORK_IPV6, .mode = NETWORK_OFF});

        result = (result == NetworkResult::SUCCESS) ? stopped : result;
    }

    return result;
}

bool NetworkInterfaceConfigured(minstd::string_view name)
{
    const InterfaceResult interface = FindInterface(name);

    LockGuard locked(settings_lock);

    return interface && interface->settings_.ipv4_;
}
