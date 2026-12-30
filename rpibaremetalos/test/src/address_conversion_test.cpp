// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "net/address_conversion.h"

namespace
{
    using minimaltcpip::ip_address;
    using minimaltcpip::ipv4_address;
    using minimaltcpip::ipv6_address;
    using minimaltcpip::ipv6_settings;
    using minstd::byte_view;
    using minstd::equal_bytes;

    template <size_t N>
    bool AllZero(const uint8_t (&bytes)[N])
    {
        const uint8_t zeros[N] = {};

        return equal_bytes(byte_view(bytes), byte_view(zeros));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(AddressConversionTests)
    {};

    TEST_GROUP(NetworkConfigurationConversionTests)
    {};
#pragma GCC diagnostic pop

    TEST(AddressConversionTests, AddressesOfBothFamiliesSurviveTheRoundTrip)
    {
        for (const minstd::string_view text : {minstd::string_view("10.0.2.15"), minstd::string_view("2001:db8::1:2")})
        {
            const ip_address address = *ip_address::from_string(text);
            const NetworkAddress converted = AddressOf(address, 8080);

            CHECK_EQUAL(8080, converted.port);
            CHECK_TRUE(AddressFrom(converted) == address);
        }

        CHECK_EQUAL(NETWORK_IPV4, AddressOf(*ip_address::from_string("10.0.2.15"), 1).family);
        CHECK_EQUAL(NETWORK_IPV6, AddressOf(*ip_address::from_string("2001:db8::1:2"), 1).family);
    }

    TEST(AddressConversionTests, AnAddressOfNoFamilyIsNone)
    {
        CHECK_FALSE(AddressFrom(NetworkAddress{}).has_value());
        CHECK_FALSE(AddressFrom(NetworkAddress{.family = 0xFF, .port = 0, .bytes = {}}).has_value());
    }

    TEST(NetworkConfigurationConversionTests, Ipv4SettingsBecomeAStaticConfiguration)
    {
        const NetworkConfiguration configuration = ConfigurationOf(minimaltcpip::network_stack::configuration{
            .ip_address_ = *ipv4_address::from_string("10.0.2.15"),
            .prefix_length_ = 24,
            .gateway_ip_address_ = *ipv4_address::from_string("10.0.2.2"),
            .dns_server_ip_address_ = *ipv4_address::from_string("10.0.2.3")});

        CHECK_EQUAL(NETWORK_IPV4, configuration.family);
        CHECK_EQUAL(NETWORK_STATIC, configuration.mode);
        CHECK_EQUAL(24, configuration.prefix_length);
        CHECK_TRUE(Ipv4From(configuration.address) == *ipv4_address::from_string("10.0.2.15"));
        CHECK_TRUE(Ipv4From(configuration.gateway) == *ipv4_address::from_string("10.0.2.2"));
        CHECK_TRUE(Ipv4From(configuration.dns_server) == *ipv4_address::from_string("10.0.2.3"));
    }

    TEST(NetworkConfigurationConversionTests, Ipv6SettingsKeepEverythingGiven)
    {
        ipv6_settings settings = {.autoconfigure_ = false,
                                  .address_ = *ipv6_address::from_prefix_string("2001:db8::50/64"),
                                  .gateway_ = *ipv6_address::from_string("fe80::1"),
                                  .dns_server_ = *ipv6_address::from_string("2001:db8::53")};

        const minimaltcpip::stack_key::bytes_type secret = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        settings.identifier_secret_ = secret;

        const NetworkConfiguration configuration = ConfigurationOf(settings);

        CHECK_EQUAL(NETWORK_IPV6, configuration.family);
        CHECK_EQUAL(NETWORK_STATIC, configuration.mode);
        CHECK_EQUAL(64, configuration.prefix_length);
        CHECK_TRUE(Ipv6From(configuration.address) == *ipv6_address::from_string("2001:db8::50"));
        CHECK_TRUE(Ipv6From(configuration.gateway) == *ipv6_address::from_string("fe80::1"));
        CHECK_TRUE(Ipv6From(configuration.dns_server) == *ipv6_address::from_string("2001:db8::53"));
        CHECK_TRUE(equal_bytes(byte_view(configuration.identifier_secret), byte_view(secret)));
    }

    TEST(NetworkConfigurationConversionTests, Ipv6SettingsNotGivenAreZero)
    {
        const NetworkConfiguration configuration = ConfigurationOf(ipv6_settings{});

        CHECK_EQUAL(NETWORK_AUTOMATIC, configuration.mode);
        CHECK_EQUAL(0, configuration.prefix_length);
        CHECK_TRUE(AllZero(configuration.address));
        CHECK_TRUE(AllZero(configuration.gateway));
        CHECK_TRUE(AllZero(configuration.dns_server));
        CHECK_TRUE(AllZero(configuration.identifier_secret));
    }
} // namespace
