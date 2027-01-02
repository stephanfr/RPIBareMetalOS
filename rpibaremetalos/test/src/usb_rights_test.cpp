// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "../../userland/drivers/usb/usb_rights.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <bytes>
#include <string_view>

#include "fake_client_grants.h"
#include "record_builder.h"

namespace
{
    constexpr uint32_t CHANNEL = 1;

    enum Which : uint32_t
    {
        LIST = 0,
        READ = 1,
        WRITE = 2,
        COUNT = 3
    };

    struct Attribute
    {
        minstd::string_view name_;
        uint32_t which_;
    };

    const Attribute ATTRIBUTES[COUNT] = {{USB_SCOPE_LIST, LIST}, {USB_SCOPE_READ_BLOCKS, READ}, {USB_SCOPE_WRITE_BLOCKS, WRITE}};

    void Line(RecordBuilder &builder, const Attribute *attributes, size_t count)
    {
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_USB);

        for (size_t i = 0; i < count; i++)
        {
            builder.Attribute(attributes[i].name_);
        }
    }

    void Give(FakeClientGrants &grants, RecordBuilder &builder, uint32_t client, const Attribute *attributes, size_t count)
    {
        builder.Clear();
        Line(builder, attributes, count);

        grants.Set(client, builder.Entries());
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UsbRightsTests) {};
#pragma GCC diagnostic pop

    TEST(UsbRightsTests, EveryOperationAsksForTheAttributesItNeeds)
    {
        const struct OperationCase
        {
            uint32_t operation_;
            uint32_t allowed_;
        } cases[] = {
            {USB_OP_LIST, (1U << LIST)},
            {USB_OP_CAPACITY, (1U << READ) | (1U << WRITE)},
            {USB_OP_SENSE, (1U << READ) | (1U << WRITE)},
            {USB_OP_READ_BLOCKS, (1U << READ)},
            {USB_OP_WRITE_BLOCKS, (1U << WRITE)}};

        FakeClientGrants grants;
        RecordBuilder builder;

        for (const OperationCase &one : cases)
        {
            for (const Attribute &attribute : ATTRIBUTES)
            {
                Give(grants, builder, 3, &attribute, 1);

                ClientScopes scopes;

                CHECK_TRUE(scopes.Load<UsbRights>(CHANNEL, 3));

                const bool allowed = (one.allowed_ & (1U << attribute.which_)) != 0;

                if (allowed)
                {
                    CHECK_TRUE(MayAskUsbFor(scopes, one.operation_));
                }
                else
                {
                    CHECK_FALSE(MayAskUsbFor(scopes, one.operation_));
                }
            }
        }
    }

    TEST(UsbRightsTests, AnUnknownOperationIsRefusedToEveryoneButTheKernel)
    {
        FakeClientGrants grants;
        RecordBuilder builder;

        Give(grants, builder, 4, ATTRIBUTES, COUNT);

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<UsbRights>(CHANNEL, 4));
        CHECK_TRUE(MayAskUsbFor(scopes, USB_OP_LIST));

        CHECK_FALSE(MayAskUsbFor(scopes, 0));
        CHECK_FALSE(MayAskUsbFor(scopes, 6));
        CHECK_FALSE(MayAskUsbFor(scopes, 99));
        CHECK_FALSE(MayAskUsbFor(scopes, UINT32_MAX));

        ClientScopes kernel;

        CHECK_TRUE(kernel.Load<UsbRights>(CHANNEL, CHANNEL_KERNEL_CLIENT));
        CHECK_TRUE(kernel.Unlimited());
        CHECK_TRUE(MayAskUsbFor(kernel, 99));
    }

    TEST(UsbRightsTests, ALineWithoutAttributesAllowsNothing)
    {
        FakeClientGrants grants;
        RecordBuilder builder;

        builder.Clear();
        builder.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_USB);

        grants.Set(5, builder.Entries());

        ClientScopes empty;

        CHECK_TRUE(empty.Load<UsbRights>(CHANNEL, 5));

        for (uint32_t operation = USB_OP_LIST; operation <= USB_OP_SENSE; operation++)
        {
            CHECK_FALSE(MayAskUsbFor(empty, operation));
        }

        const Attribute list[] = {{USB_SCOPE_LIST, LIST}};

        Give(grants, builder, 6, list, 1);

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<UsbRights>(CHANNEL, 6));
        CHECK_TRUE(MayAskUsbFor(scopes, USB_OP_LIST));
    }

    TEST(UsbRightsTests, TwoLinesEachCountOnTheirOwn)
    {
        const Attribute list[] = {{USB_SCOPE_LIST, LIST}};
        const Attribute read[] = {{USB_SCOPE_READ_BLOCKS, READ}};

        FakeClientGrants grants;
        RecordBuilder builder;

        builder.Clear();
        Line(builder, list, 1);
        Line(builder, read, 1);

        grants.Set(7, builder.Entries());

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<UsbRights>(CHANNEL, 7));
        CHECK_TRUE(MayAskUsbFor(scopes, USB_OP_LIST));
        CHECK_TRUE(MayAskUsbFor(scopes, USB_OP_READ_BLOCKS));
        CHECK_FALSE(MayAskUsbFor(scopes, USB_OP_WRITE_BLOCKS));
        CHECK_TRUE(MayAskUsbFor(scopes, USB_OP_SENSE));
    }

    TEST(UsbRightsTests, UnderstandsExactlyTheNamesItLists)
    {
        const minstd::string_view names(USB_UNDERSTANDS);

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

            const ScopeAttribute attribute = {.name_ = name, .value_type_ = PROGRAM_VALUE_NONE, .number_ = 0, .text_ = nullptr, .text_length_ = 0};

            CHECK_TRUE(UsbRights::Understands(attribute));

            ScopeAttribute wrong = attribute;

            wrong.value_type_ = PROGRAM_VALUE_NUMBER;
            CHECK_FALSE(UsbRights::Understands(wrong));

            offset = end + 1;
        }

        const char other[] = "read-all";
        char name[PROGRAM_ATTRIBUTE_NAME_LENGTH] = {};

        memcpy(name, other, sizeof(other) - 1);

        const ScopeAttribute attribute = {.name_ = name, .value_type_ = PROGRAM_VALUE_NONE, .number_ = 0, .text_ = nullptr, .text_length_ = 0};

        CHECK_FALSE(UsbRights::Understands(attribute));
    }
} // namespace
