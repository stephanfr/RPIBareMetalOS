// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "../../userland/runtime/client_scopes.h"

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
    constexpr uint32_t CHANNEL = 2;
    constexpr uint32_t CLIENTS = 4;

    constexpr size_t ALPHA_AT = sizeof(ProgramRecordEntry);
    constexpr size_t BETA_AT = ALPHA_AT + sizeof(ProgramRecordAttribute);
    constexpr size_t GAMMA_AT = BETA_AT + sizeof(ProgramRecordAttribute) + sizeof(uint64_t);

    struct TestRights
    {
        static bool Understands(const ScopeAttribute &attribute)
        {
            return attribute.Is("alpha", PROGRAM_VALUE_NONE) || attribute.Is("beta", PROGRAM_VALUE_NUMBER) || attribute.Is("gamma", PROGRAM_VALUE_TEXT) ||
                   attribute.Is("delta", PROGRAM_VALUE_NONE);
        }
    };

    bool Has(const ScopeAttribute &attribute, minstd::string_view name)
    {
        return minstd::string_view(attribute.name_) == name;
    }

    auto Allows(minstd::string_view name)
    {
        return [name](const ScopeLine &line)
               {
                   bool seen = false;

                   line.ForEach([&seen, name](const ScopeAttribute &attribute)
                                {
                                    seen = seen || Has(attribute, name);
                                });

                   return seen;
               };
    }

    bool HasALine(const ClientScopes &scopes)
    {
        return scopes.AnyLine([](const ScopeLine &)
                              {
                                  return true;
                              });
    }

    size_t OneLine(uint8_t *entries)
    {
        RecordBuilder builder;

        builder.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        builder.Attribute("alpha");
        builder.Attribute("beta", static_cast<uint64_t>(7));
        builder.Attribute("gamma", minstd::string_view("hi"));

        const size_t size = builder.EntriesSize();

        memcpy(entries, builder.Record().entries_, size);

        return size;
    }

    void SetField(uint8_t *at, size_t offset, uint16_t value)
    {
        memcpy(at + offset, &value, sizeof(value));
    }

    void MakeTheEntryTooShort(uint8_t *entries, size_t &)
    {
        SetField(entries, offsetof(ProgramRecordEntry, length_), static_cast<uint16_t>(sizeof(ProgramRecordEntry) - 1));
    }

    void MakeTheEntryTooLong(uint8_t *entries, size_t &size)
    {
        SetField(entries, offsetof(ProgramRecordEntry, length_), static_cast<uint16_t>(size + 1));
    }

    void MakeBytesAfterTheLastEntry(uint8_t *, size_t &size)
    {
        size += 4;
    }

    void MakeAValueLongerThanItsLine(uint8_t *entries, size_t &size)
    {
        SetField(entries + GAMMA_AT, offsetof(ProgramRecordAttribute, value_length_), static_cast<uint16_t>(size));
    }

    void MakeANumberThatIsNotEightBytes(uint8_t *entries, size_t &)
    {
        SetField(entries + BETA_AT, offsetof(ProgramRecordAttribute, value_length_), 4);
    }

    void MakeANameWithoutItsNul(uint8_t *entries, size_t &)
    {
        memset(entries + ALPHA_AT, 'x', sizeof(ProgramRecordAttribute::name_));
    }

    using MakeMalformed = void (*)(uint8_t *entries, size_t &size);

    const MakeMalformed MALFORMED[] = {MakeTheEntryTooShort,  MakeTheEntryTooLong,          MakeBytesAfterTheLastEntry,
                                       MakeAValueLongerThanItsLine, MakeANumberThatIsNotEightBytes, MakeANameWithoutItsNul};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ClientScopesTests) {};
    TEST_GROUP(ScopeLineTests) {};
    TEST_GROUP(ScopesOfClientsTests) {};
#pragma GCC diagnostic pop

    TEST(ClientScopesTests, AClientWithoutAGrantAsksForNothing)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");

        grants.Set(4, line.Entries());

        ClientScopes asked;

        CHECK_TRUE(asked.Load<TestRights>(CHANNEL, 4));
        CHECK_FALSE(asked.Unlimited());
        CHECK_TRUE(HasALine(asked));

        ClientScopes none;

        none.Load<TestRights>(CHANNEL, 5);

        CHECK_FALSE(none.Unlimited());
        CHECK_FALSE(HasALine(none));
    }

    TEST(ClientScopesTests, AClientThatHasExitedAsksForNothing)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");

        grants.Set(6, line.Entries());

        ClientScopes before;

        CHECK_TRUE(before.Load<TestRights>(CHANNEL, 6));
        CHECK_TRUE(HasALine(before));

        grants.Exit(6);

        ClientScopes after;

        after.Load<TestRights>(CHANNEL, 6);

        CHECK_FALSE(after.Unlimited());
        CHECK_FALSE(HasALine(after));
    }

    TEST(ClientScopesTests, TheKernelIsUnlimitedOnlyWhenTheKernelSaysSo)
    {
        FakeClientGrants grants;

        ClientScopes kernel;

        CHECK_TRUE(kernel.Load<TestRights>(CHANNEL, CHANNEL_KERNEL_CLIENT));
        CHECK_TRUE(kernel.Unlimited());

        int visits = 0;

        CHECK_TRUE(kernel.AnyLine([&visits](const ScopeLine &)
                                  {
                                      visits++;
                                      return true;
                                  }));

        CHECK_EQUAL(0, visits);

        grants.KernelCalls(false);

        ClientScopes not_the_kernel;

        not_the_kernel.Load<TestRights>(CHANNEL, CHANNEL_KERNEL_CLIENT);

        CHECK_FALSE(not_the_kernel.Unlimited());
        CHECK_FALSE(HasALine(not_the_kernel));
    }

    TEST(ClientScopesTests, AnyLineVisitsEachLineAndStopsAtTheFirstThatAllows)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");
        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("beta", static_cast<uint64_t>(3));
        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("gamma", minstd::string_view("x"));

        grants.Set(7, line.Entries());

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<TestRights>(CHANNEL, 7));

        int visits = 0;
        int attributes = 0;

        CHECK_FALSE(scopes.AnyLine([&visits, &attributes](const ScopeLine &line)
                                   {
                                       visits++;

                                       line.ForEach([&attributes](const ScopeAttribute &)
                                                    {
                                                        attributes++;
                                                    });

                                       return false;
                                   }));

        CHECK_EQUAL(3, visits);
        CHECK_EQUAL(3, attributes);

        visits = 0;
        attributes = 0;

        CHECK_TRUE(scopes.AnyLine([&visits, &attributes](const ScopeLine &line)
                                  {
                                      visits++;

                                      line.ForEach([&attributes](const ScopeAttribute &)
                                                   {
                                                       attributes++;
                                                   });

                                      return true;
                                  }));

        CHECK_EQUAL(1, visits);
        CHECK_EQUAL(1, attributes);
    }

    TEST(ClientScopesTests, AttributesOfTwoLinesAreNeverSeenTogether)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");
        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("delta");

        grants.Set(8, line.Entries());

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<TestRights>(CHANNEL, 8));

        bool saw_alpha[2] = {false, false};
        bool saw_delta[2] = {false, false};
        int lines = 0;

        scopes.AnyLine([&lines, &saw_alpha, &saw_delta](const ScopeLine &line)
                       {
                           if (lines >= 2)
                           {
                               return false;
                           }

                           const int index = lines;

                           lines++;

                           line.ForEach([&index, &saw_alpha, &saw_delta](const ScopeAttribute &attribute)
                                        {
                                            saw_alpha[index] = saw_alpha[index] || attribute.Is("alpha");
                                            saw_delta[index] = saw_delta[index] || attribute.Is("delta");
                                        });

                           return false;
                       });

        CHECK_EQUAL(2, lines);
        CHECK_TRUE(saw_alpha[0]);
        CHECK_FALSE(saw_delta[0]);
        CHECK_TRUE(saw_delta[1]);
        CHECK_FALSE(saw_alpha[1]);
    }

    TEST(ClientScopesTests, OneAttributeThatIsNotUnderstoodTakesEverythingFromTheClient)
    {
        for (const bool on_its_own_line : {false, true})
        {
            for (int kind = 0; kind < 4; kind++)
            {
                FakeClientGrants grants;
                RecordBuilder record;

                record.Entry(PROGRAM_ENTRY_CHANNEL, "network");
                record.Attribute("alpha");

                if (on_its_own_line)
                {
                    record.Entry(PROGRAM_ENTRY_CHANNEL, "network");
                }

                switch (kind)
                {
                case 0:
                    record.Attribute("delta");
                    break;
                case 1:
                    record.Attribute("omega");
                    break;
                case 2:
                    record.Attribute("beta");
                    break;
                default:
                    record.Attribute("alpha", uint64_t{1});
                    break;
                }

                grants.Set(14, record.Entries());

                ClientScopes scopes;
                const bool understood = (kind == 0);

                CHECK_EQUAL(understood, scopes.Load<TestRights>(CHANNEL, 14));
                CHECK_EQUAL(understood, HasALine(scopes));
            }
        }
    }

    TEST(ClientScopesTests, MalformedBytesTakeEverythingFromTheClient)
    {
        for (MakeMalformed make : MALFORMED)
        {
            uint8_t raw[PROGRAM_RECORD_ENTRIES_SIZE] = {};
            size_t size = OneLine(raw);

            FakeClientGrants good;

            good.Set(2, minstd::byte_view(raw, size));

            ClientScopes scopes;

            CHECK_TRUE(scopes.Load<TestRights>(CHANNEL, 2));
            CHECK_TRUE(HasALine(scopes));

            make(raw, size);

            FakeClientGrants broken;

            broken.Set(3, minstd::byte_view(raw, size));

            ClientScopes nothing;

            nothing.Load<TestRights>(CHANNEL, 3);

            CHECK_FALSE(nothing.Unlimited());
            CHECK_FALSE(HasALine(nothing));
        }
    }

    TEST(ScopeLineTests, ForEachGivesEveryAttributeNameItsValueAndItsLength)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");
        line.Attribute("beta", static_cast<uint64_t>(0x1122334455667788ULL));
        line.Attribute("gamma", minstd::string_view("three"));

        grants.Set(9, line.Entries());

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<TestRights>(CHANNEL, 9));

        int names = 0;
        uint64_t number = 0;
        size_t text_length = 0;
        const char *text = nullptr;

        scopes.AnyLine([&names, &number, &text_length, &text](const ScopeLine &line)
                       {
                           CHECK_TRUE(line.ForEach([&names, &number, &text_length, &text](const ScopeAttribute &attribute)
                                                   {
                                                       names++;

                                                       if (attribute.Is("alpha"))
                                                       {
                                                           CHECK_EQUAL(static_cast<uint32_t>(PROGRAM_VALUE_NONE), attribute.value_type_);
                                                           CHECK_EQUAL(static_cast<uint32_t>(0), attribute.text_length_);
                                                           CHECK_TRUE(attribute.number_ == 0);
                                                       }
                                                       else if (attribute.Is("beta"))
                                                       {
                                                           CHECK_EQUAL(static_cast<uint32_t>(PROGRAM_VALUE_NUMBER), attribute.value_type_);
                                                           number = attribute.number_;
                                                       }
                                                       else if (attribute.Is("gamma"))
                                                       {
                                                           CHECK_EQUAL(static_cast<uint32_t>(PROGRAM_VALUE_TEXT), attribute.value_type_);
                                                           text = attribute.text_;
                                                           text_length = attribute.text_length_;
                                                       }
                                                   }));

                           return true;
                       });

        CHECK_EQUAL(3, names);
        CHECK_EQUAL(static_cast<uint64_t>(0x1122334455667788ULL), number);
        CHECK_EQUAL(static_cast<size_t>(5), text_length);
        CHECK_TRUE(minstd::string_view(text, text_length) == minstd::string_view("three"));
    }

    TEST(ScopeLineTests, IsComparesTheWholeNameAndTheTypeOfTheValue)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");
        line.Attribute("beta", static_cast<uint64_t>(1));

        grants.Set(10, line.Entries());

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<TestRights>(CHANNEL, 10));

        int attributes = 0;

        scopes.AnyLine([&attributes](const ScopeLine &line)
                       {
                           CHECK_TRUE(line.ForEach([&attributes](const ScopeAttribute &attribute)
                                                   {
                                                       attributes++;

                                                       if (attribute.Is("alpha"))
                                                       {
                                                           CHECK_TRUE(attribute.Is("alpha", PROGRAM_VALUE_NONE));
                                                           CHECK_FALSE(attribute.Is("alpha", PROGRAM_VALUE_NUMBER));
                                                           CHECK_FALSE(attribute.Is("alpha", PROGRAM_VALUE_TEXT));
                                                           CHECK_FALSE(attribute.Is("alph"));
                                                           CHECK_FALSE(attribute.Is("alpha1"));
                                                           CHECK_FALSE(attribute.Is("lpha"));
                                                       }
                                                       else if (attribute.Is("beta"))
                                                       {
                                                           CHECK_TRUE(attribute.Is("beta", PROGRAM_VALUE_NUMBER));
                                                           CHECK_FALSE(attribute.Is("beta", PROGRAM_VALUE_NONE));
                                                           CHECK_FALSE(attribute.Is("beta", PROGRAM_VALUE_TEXT));
                                                       }
                                                   }));

                           return true;
                       });

        CHECK_EQUAL(2, attributes);
    }

    TEST(ScopesOfClientsTests, AsksTheKernelOnceForAClientItStillHas)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");

        grants.Set(11, line.Entries());

        ScopesOfClients<TestRights, CLIENTS> clients;

        CHECK_EQUAL(static_cast<uint32_t>(0), grants.Asked());

        CHECK_TRUE(clients.Of(CHANNEL, 11).AnyLine(Allows("alpha")));
        CHECK_EQUAL(static_cast<uint32_t>(1), grants.Asked());

        CHECK_TRUE(clients.Of(CHANNEL, 11).AnyLine(Allows("alpha")));
        CHECK_EQUAL(static_cast<uint32_t>(1), grants.Asked());
    }

    TEST(ScopesOfClientsTests, KeepsAClientsLinesOnTwoChannelsApart)
    {
        FakeClientGrants grants;
        RecordBuilder first;
        RecordBuilder second;

        first.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        first.Attribute("alpha");
        second.Entry(PROGRAM_ENTRY_CHANNEL, "filesystem");

        ScopesOfClients<TestRights, CLIENTS> clients;

        grants.Set(13, first.Entries());
        CHECK_TRUE(clients.Of(CHANNEL, 13).AnyLine(Allows("alpha")));

        grants.Set(13, second.Entries());
        CHECK_FALSE(clients.Of(CHANNEL + 1, 13).AnyLine(Allows("alpha")));
        CHECK_TRUE(clients.Of(CHANNEL, 13).AnyLine(Allows("alpha")));
        CHECK_EQUAL(static_cast<uint32_t>(2), grants.Asked());
    }

    TEST(ScopesOfClientsTests, AsksTheKernelAgainAfterForget)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");

        grants.Set(12, line.Entries());

        ScopesOfClients<TestRights, CLIENTS> clients;

        CHECK_TRUE(clients.Of(CHANNEL, 12).AnyLine(Allows("alpha")));
        CHECK_EQUAL(static_cast<uint32_t>(1), grants.Asked());

        clients.Forget(12);

        CHECK_TRUE(clients.Of(CHANNEL, 12).AnyLine(Allows("alpha")));
        CHECK_EQUAL(static_cast<uint32_t>(2), grants.Asked());
    }

    TEST(ScopesOfClientsTests, ForgetsAClientOnceMoreThanItHoldsHaveAsked)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");

        ScopesOfClients<TestRights, CLIENTS> clients;

        grants.Set(20, line.Entries());

        CHECK_TRUE(clients.Of(CHANNEL, 20).AnyLine(Allows("alpha")));
        CHECK_EQUAL(static_cast<uint32_t>(1), grants.Asked());

        for (uint32_t client = 21; client < 21 + CLIENTS; client++)
        {
            grants.Set(client, line.Entries());

            CHECK_TRUE(clients.Of(CHANNEL, client).AnyLine(Allows("alpha")));
        }

        CHECK_EQUAL(static_cast<uint32_t>(1 + CLIENTS), grants.Asked());

        CHECK_TRUE(clients.Of(CHANNEL, 20).AnyLine(Allows("alpha")));

        CHECK_EQUAL(static_cast<uint32_t>(2 + CLIENTS), grants.Asked());
    }

    TEST(ScopesOfClientsTests, AsksTheKernelEveryTimeForItsId)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");

        grants.Set(25, line.Entries());

        ScopesOfClients<TestRights, CLIENTS> clients;

        for (uint32_t i = 0; i < 3; i++)
        {
            const ClientScopes &kernel = clients.Of(CHANNEL, CHANNEL_KERNEL_CLIENT);

            int visits = 0;

            CHECK_TRUE(kernel.Unlimited());
            CHECK_TRUE(kernel.AnyLine([&visits](const ScopeLine &)
                                      {
                                          visits++;
                                          return true;
                                      }));

            CHECK_EQUAL(0, visits);
        }

        CHECK_EQUAL(static_cast<uint32_t>(3), grants.Asked());

        CHECK_TRUE(clients.Of(CHANNEL, 25).AnyLine(Allows("alpha")));
        CHECK_EQUAL(static_cast<uint32_t>(4), grants.Asked());
    }

    TEST(ScopesOfClientsTests, DoesNotKeepAFailure)
    {
        FakeClientGrants grants;
        RecordBuilder line;

        line.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        line.Attribute("alpha");

        grants.Set(26, line.Entries());

        ScopesOfClients<TestRights, CLIENTS> clients;

        CHECK_TRUE(clients.Of(CHANNEL, 26).AnyLine(Allows("alpha")));

        CHECK_FALSE(clients.Of(CHANNEL, 27).AnyLine(Allows("alpha")));
        CHECK_FALSE(clients.Of(CHANNEL, 27).AnyLine(Allows("alpha")));

        grants.Set(28, line.Entries());

        CHECK_TRUE(clients.Of(CHANNEL, 28).AnyLine(Allows("alpha")));
        CHECK_TRUE(clients.Of(CHANNEL, 28).AnyLine(Allows("alpha")));

        CHECK_EQUAL(static_cast<uint32_t>(4), grants.Asked());
    }

    TEST(ScopesOfClientsTests, ARequestFromTheKernelLeavesTheOthersAsTheyWere)
    {
        FakeClientGrants grants;
        RecordBuilder alpha;
        RecordBuilder delta;

        alpha.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        alpha.Attribute("alpha");

        delta.Entry(PROGRAM_ENTRY_CHANNEL, "network");
        delta.Attribute("delta");

        grants.Set(29, alpha.Entries());
        grants.Set(30, delta.Entries());

        ScopesOfClients<TestRights, CLIENTS> clients;

        CHECK_TRUE(clients.Of(CHANNEL, 29).AnyLine(Allows("alpha")));
        CHECK_TRUE(clients.Of(CHANNEL, 30).AnyLine(Allows("delta")));

        CHECK_TRUE(clients.Of(CHANNEL, CHANNEL_KERNEL_CLIENT).Unlimited());

        CHECK_TRUE(clients.Of(CHANNEL, 29).AnyLine(Allows("alpha")));
        CHECK_FALSE(clients.Of(CHANNEL, 29).AnyLine(Allows("delta")));
        CHECK_TRUE(clients.Of(CHANNEL, 30).AnyLine(Allows("delta")));
        CHECK_FALSE(clients.Of(CHANNEL, 30).AnyLine(Allows("alpha")));

        CHECK_EQUAL(static_cast<uint32_t>(3), grants.Asked());
    }
} // namespace
