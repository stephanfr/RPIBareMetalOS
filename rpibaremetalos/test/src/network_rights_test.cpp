// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "../../userland/services/network/network_rights.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <bytes>
#include <initializer_list>
#include <string_view>

#include "fake_client_grants.h"
#include "record_builder.h"

namespace
{
    constexpr uint32_t CHANNEL = 1;

    struct Attribute
    {
        minstd::string_view name_;
        bool number_;
        uint64_t value_;
    };

    const Attribute OTHERS[] = {{NETWORK_SCOPE_CONNECT, false, 0},
                                {NETWORK_SCOPE_LISTEN_TCP, true, 5432},
                                {NETWORK_SCOPE_LISTEN_ANY, false, 0},
                                {NETWORK_SCOPE_UDP, false, 0},
                                {NETWORK_SCOPE_LOOKUP, false, 0},
                                {NETWORK_SCOPE_PING, false, 0},
                                {NETWORK_SCOPE_STATUS, false, 0},
                                {NETWORK_SCOPE_CONNECTIONS, true, 4}};

    void Line(RecordBuilder &builder, const Attribute *attributes, size_t count)
    {
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_NETWORK);

        for (size_t i = 0; i < count; i++)
        {
            if (attributes[i].number_)
            {
                builder.Attribute(attributes[i].name_, attributes[i].value_);
            }
            else
            {
                builder.Attribute(attributes[i].name_);
            }
        }
    }

    void Give(FakeClientGrants &grants, RecordBuilder &builder, uint32_t client, const Attribute *attributes, size_t count)
    {
        builder.Clear();
        Line(builder, attributes, count);

        grants.Set(client, builder.Entries());
    }

    uint32_t TypeOf(minstd::string_view name)
    {
        return ((name == minstd::string_view(NETWORK_SCOPE_LISTEN_TCP)) || (name == minstd::string_view(NETWORK_SCOPE_CONNECTIONS))) ? PROGRAM_VALUE_NUMBER : PROGRAM_VALUE_NONE;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(NetworkRightsTests) {};
#pragma GCC diagnostic pop

    TEST(NetworkRightsTests, EveryOperationAsksForItsOwnAttribute)
    {
        const struct OperationCase
        {
            uint32_t operation_;
            minstd::string_view name_;
            bool number_;
            uint64_t value_;
            uint32_t port_;
        } cases[] = {
            {NETWORK_CONNECT, NETWORK_SCOPE_CONNECT, false, 0, 0},
            {NETWORK_LISTEN, NETWORK_SCOPE_LISTEN_TCP, true, 5432, 5432},
            {NETWORK_LISTEN, NETWORK_SCOPE_LISTEN_ANY, false, 0, 80},
            {NETWORK_ACCEPT, NETWORK_SCOPE_LISTEN_ANY, false, 0, 80},
            {NETWORK_ACCEPT, NETWORK_SCOPE_LISTEN_TCP, true, 5432, 5432},
            {NETWORK_OPEN_UDP, NETWORK_SCOPE_UDP, false, 0, 0},
            {NETWORK_LOOKUP, NETWORK_SCOPE_LOOKUP, false, 0, 0},
            {NETWORK_PING, NETWORK_SCOPE_PING, false, 0, 0},
            {NETWORK_INTERFACE, NETWORK_SCOPE_STATUS, false, 0, 0},
            {NETWORK_DHCP, NETWORK_SCOPE_STATUS, false, 0, 0},
            {NETWORK_IPV6_STATUS, NETWORK_SCOPE_STATUS, false, 0, 0},
            {NETWORK_NEIGHBOURS, NETWORK_SCOPE_STATUS, false, 0, 0},
            {NETWORK_COUNTERS, NETWORK_SCOPE_STATUS, false, 0, 0}};

        FakeClientGrants grants;
        RecordBuilder builder;

        for (const OperationCase &one : cases)
        {
            const Attribute only[] = {{one.name_, one.number_, one.value_}};

            Give(grants, builder, 3, only, 1);

            ClientScopes scopes;

            CHECK_TRUE(scopes.Load<NetworkRights>(CHANNEL, 3));

            const NetworkUse use = {.operation_ = one.operation_, .port_ = one.port_, .connections_ = 0};

            CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(scopes, use));

            for (const Attribute &other : OTHERS)
            {
                const bool listens = (one.operation_ == NETWORK_LISTEN) || (one.operation_ == NETWORK_ACCEPT);

                if ((other.name_ == one.name_) || (listens && (other.name_ == minstd::string_view(NETWORK_SCOPE_LISTEN_ANY))))
                {
                    continue;
                }

                const Attribute wrong[] = {{other.name_, other.number_, other.value_}};

                Give(grants, builder, 4, wrong, 1);

                ClientScopes nothing;

                CHECK_TRUE(nothing.Load<NetworkRights>(CHANNEL, 4));
                CHECK_EQUAL(static_cast<int32_t>(NETWORK_NOT_PERMITTED), CheckNetworkUse(nothing, use));
            }
        }
    }

    TEST(NetworkRightsTests, APortIsAllowedByItsOwnNumberOnly)
    {
        const Attribute line[] = {{NETWORK_SCOPE_LISTEN_TCP, true, 80}, {NETWORK_SCOPE_LISTEN_TCP, true, 443}};

        FakeClientGrants grants;
        RecordBuilder builder;

        Give(grants, builder, 13, line, 2);

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<NetworkRights>(CHANNEL, 13));

        for (const uint32_t operation : {uint32_t{NETWORK_LISTEN}, uint32_t{NETWORK_ACCEPT}})
        {
            for (const uint32_t port : {80U, 443U})
            {
                CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(scopes, {.operation_ = operation, .port_ = port}));
            }

            for (const uint32_t port : {0U, 79U, 81U, 8080U, 65535U})
            {
                CHECK_EQUAL(static_cast<int32_t>(NETWORK_NOT_PERMITTED), CheckNetworkUse(scopes, {.operation_ = operation, .port_ = port}));
            }
        }
    }

    TEST(NetworkRightsTests, ALineWithoutAttributesAllowsNothing)
    {
        const struct OperationCase
        {
            uint32_t operation_;
            uint32_t port_;
        } cases[] = {{NETWORK_INTERFACE, 1}, {NETWORK_CONNECT, 0}, {NETWORK_LISTEN, 5432}, {NETWORK_LOOKUP, 0}, {NETWORK_PING, 0}, {NETWORK_COUNTERS, 0}};

        FakeClientGrants grants;
        RecordBuilder builder;

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_NETWORK);

        grants.Set(5, builder.Entries());

        ClientScopes empty;

        CHECK_TRUE(empty.Load<NetworkRights>(CHANNEL, 5));

        for (const OperationCase &one : cases)
        {
            const NetworkUse use = {.operation_ = one.operation_, .port_ = one.port_, .connections_ = 0};

            CHECK_EQUAL(static_cast<int32_t>(NETWORK_NOT_PERMITTED), CheckNetworkUse(empty, use));
        }

        const Attribute lookup[] = {{NETWORK_SCOPE_LOOKUP, false, 0}};

        Give(grants, builder, 6, lookup, 1);

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<NetworkRights>(CHANNEL, 6));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(scopes, {.operation_ = NETWORK_LOOKUP, .port_ = 0, .connections_ = 0}));
    }

    TEST(NetworkRightsTests, ConnectionsCountWhatTheClientWouldHave)
    {
        const Attribute two[] = {{NETWORK_SCOPE_CONNECT, false, 0}, {NETWORK_SCOPE_CONNECTIONS, true, 2}};
        const Attribute none[] = {{NETWORK_SCOPE_CONNECT, false, 0}, {NETWORK_SCOPE_LOOKUP, false, 0}, {NETWORK_SCOPE_CONNECTIONS, true, 0}};
        const Attribute listening[] = {{NETWORK_SCOPE_LISTEN_ANY, false, 0}, {NETWORK_SCOPE_CONNECTIONS, true, 0}};

        FakeClientGrants grants;
        RecordBuilder builder;

        Give(grants, builder, 7, two, 2);

        ClientScopes most;

        CHECK_TRUE(most.Load<NetworkRights>(CHANNEL, 7));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(most, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 2}));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_NO_ROOM), CheckNetworkUse(most, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 3}));

        Give(grants, builder, 8, none, 3);

        ClientScopes fewer;

        CHECK_TRUE(fewer.Load<NetworkRights>(CHANNEL, 8));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_NO_ROOM), CheckNetworkUse(fewer, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 1}));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(fewer, {.operation_ = NETWORK_LOOKUP, .port_ = 0, .connections_ = 0}));

        Give(grants, builder, 9, listening, 2);

        ClientScopes others;

        CHECK_TRUE(others.Load<NetworkRights>(CHANNEL, 9));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(others, {.operation_ = NETWORK_LISTEN, .port_ = 80, .connections_ = 0}));
    }

    TEST(NetworkRightsTests, TheSmallestOfSeveralLimitsOnOneLineCounts)
    {
        const Attribute line[] = {{NETWORK_SCOPE_CONNECT, false, 0}, {NETWORK_SCOPE_CONNECTIONS, true, 5}, {NETWORK_SCOPE_CONNECTIONS, true, 2}};

        FakeClientGrants grants;
        RecordBuilder builder;

        Give(grants, builder, 10, line, 3);

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<NetworkRights>(CHANNEL, 10));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(scopes, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 2}));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_NO_ROOM), CheckNetworkUse(scopes, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 3}));
    }

    TEST(NetworkRightsTests, TwoLinesAreNotMixedIntoOne)
    {
        const Attribute first[] = {{NETWORK_SCOPE_CONNECT, false, 0}, {NETWORK_SCOPE_CONNECTIONS, true, 2}};
        const Attribute second[] = {{NETWORK_SCOPE_LISTEN_TCP, true, 80}, {NETWORK_SCOPE_CONNECTIONS, true, 5}};

        FakeClientGrants grants;
        RecordBuilder builder;

        builder.Clear();
        Line(builder, first, 2);
        Line(builder, second, 2);

        grants.Set(11, builder.Entries());

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<NetworkRights>(CHANNEL, 11));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(scopes, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 2}));
        CHECK_FALSE(CheckNetworkUse(scopes, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 5}) == NETWORK_SUCCESS);
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_NO_ROOM), CheckNetworkUse(scopes, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 6}));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(scopes, {.operation_ = NETWORK_LISTEN, .port_ = 80, .connections_ = 5}));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_NOT_PERMITTED), CheckNetworkUse(scopes, {.operation_ = NETWORK_LISTEN, .port_ = 81, .connections_ = 5}));
    }

    TEST(NetworkRightsTests, RoomDoesNotMakeWhatIsNotAllowed)
    {
        const Attribute line[] = {{NETWORK_SCOPE_LISTEN_ANY, false, 0}, {NETWORK_SCOPE_CONNECTIONS, true, 100}};

        FakeClientGrants grants;
        RecordBuilder builder;

        Give(grants, builder, 12, line, 2);

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<NetworkRights>(CHANNEL, 12));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_NOT_PERMITTED), CheckNetworkUse(scopes, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 0}));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(scopes, {.operation_ = NETWORK_LISTEN, .port_ = 9, .connections_ = 100}));
    }

    TEST(NetworkRightsTests, TheKernelMayDoEverything)
    {
        FakeClientGrants grants;

        ClientScopes kernel;

        CHECK_TRUE(kernel.Load<NetworkRights>(CHANNEL, CHANNEL_KERNEL_CLIENT));
        CHECK_TRUE(kernel.Unlimited());
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(kernel, {.operation_ = NETWORK_CONNECT, .port_ = 0, .connections_ = 1000}));
        CHECK_EQUAL(static_cast<int32_t>(NETWORK_SUCCESS), CheckNetworkUse(kernel, {.operation_ = NETWORK_LISTEN, .port_ = 80, .connections_ = 1000}));
    }

    TEST(NetworkRightsTests, UnderstandsExactlyTheNamesItLists)
    {
        const minstd::string_view names(NETWORK_UNDERSTANDS);

        size_t offset = 0;

        while (offset < names.size())
        {
            size_t end = offset;

            while ((end < names.size()) && (names[end] != ' '))
            {
                end++;
            }

            const minstd::string_view word = names.substr(offset, end - offset);

            char name[PROGRAM_ATTRIBUTE_NAME_LENGTH] = {};

            memcpy(name, word.data(), word.size());

            const ScopeAttribute attribute = {.name_ = name, .value_type_ = TypeOf(word), .number_ = 0, .text_ = nullptr, .text_length_ = 0};

            CHECK_TRUE(NetworkRights::Understands(attribute));

            ScopeAttribute wrong = attribute;

            wrong.value_type_ = (attribute.value_type_ == PROGRAM_VALUE_NONE) ? PROGRAM_VALUE_NUMBER : PROGRAM_VALUE_NONE;

            CHECK_FALSE(NetworkRights::Understands(wrong));

            offset = end + 1;
        }

        const char other[] = "listen-udp";
        char name[PROGRAM_ATTRIBUTE_NAME_LENGTH] = {};

        memcpy(name, other, sizeof(other) - 1);

        const ScopeAttribute attribute = {.name_ = name, .value_type_ = PROGRAM_VALUE_NONE, .number_ = 0, .text_ = nullptr, .text_length_ = 0};

        CHECK_FALSE(NetworkRights::Understands(attribute));
    }
} // namespace
