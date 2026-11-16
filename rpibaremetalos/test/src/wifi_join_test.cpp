// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The WiFi driver's join requests and link state are pure C in the user tree, compiled here as they are; the kernel's
//      choices before a join, and /wifi.txt, are in devices/wifi_join.h.

#include "../../userland/drivers/wifi/join.c"

#include "devices/wifi_join.h"

#include <string.h>

namespace
{
    uint64_t random_state = 0xD1B54A32D192ED03ULL;

    uint32_t NextRandom()
    {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 7;
        random_state ^= random_state << 17;

        return static_cast<uint32_t>(random_state);
    }

    uint32_t Read16(const uint8_t *at)
    {
        return static_cast<uint32_t>(at[0]) | (static_cast<uint32_t>(at[1]) << 8);
    }

    uint32_t Read32(const uint8_t *at)
    {
        return Read16(at) | (Read16(at + 2) << 16);
    }

    bool All(const uint8_t *at, uint8_t value, uint32_t length)
    {
        for (uint32_t i = 0; i < length; i++)
        {
            if (at[i] != value)
            {
                return false;
            }
        }

        return true;
    }

    const uint8_t AP[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

    Event MakeEvent(uint32_t type, uint32_t status, uint32_t reason = 0, uint16_t flags = 0)
    {
        Event event;

        memset(&event, 0, sizeof(event));
        event.type = type;
        event.status = status;
        event.reason = reason;
        event.flags = flags;
        memcpy(event.address, AP, sizeof(AP));

        return event;
    }

    void Send(Link &link, uint32_t type, uint32_t status, uint32_t reason = 0, uint16_t flags = 0)
    {
        const Event event = MakeEvent(type, status, reason, flags);

        LinkEvent(&link, &event);
    }

    Link Joining(int secure)
    {
        Link link;

        memset(&link, 0, sizeof(link));
        LinkJoin(&link, secure);

        return link;
    }

    void CheckDown(const Link &link, uint32_t cause)
    {
        CHECK_EQUAL(WIFI_LINK_DOWN, link.state);
        CHECK_EQUAL(cause, link.cause);
        CHECK_TRUE(link.changed);
    }

    WiFiScanEntry Entry(const char *ssid, uint32_t security, int16_t rssi = -50, uint8_t band = WIFI_BAND_2G)
    {
        WiFiScanEntry entry;

        memset(&entry, 0, sizeof(entry));
        entry.ssid_length = static_cast<uint8_t>(strnlen(ssid, WIFI_SSID_LENGTH));
        memcpy(entry.ssid, ssid, entry.ssid_length);
        entry.security = security;
        entry.rssi = rssi;
        entry.band = band;

        return entry;
    }

    WiFiJoinChoiceResult Choose(uint32_t security, bool has_passphrase)
    {
        const WiFiScanEntry entry = Entry("net", security);

        return ChooseWiFiJoin(&entry, 1, "net", 3, has_passphrase).result;
    }

    WiFiConfigResult Parse(const char *text, WiFiConfig &config)
    {
        return ParseWiFiConfig(text, strnlen(text, WIFI_CONFIG_MAX_SIZE), config);
    }

    constexpr uint32_t WPA2_PSK = WIFI_SECURITY_PRIVACY | WIFI_SECURITY_RSN | WIFI_SECURITY_PSK | WIFI_SECURITY_CCMP;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(JoinRequestTests)
    {};
#pragma GCC diagnostic pop

    TEST(JoinRequestTests, JoinParamsAskForAnyBssWithTheFirmwaresScan)
    {
        uint8_t params[JOIN_PARAMS_SIZE];

        CHECK_EQUAL(JOIN_PARAMS_SIZE, JoinWriteParams(params, "home", 4, nullptr));
        CHECK_EQUAL(4, Read32(params));
        CHECK_EQUAL(0, memcmp(params + 4, "home", 4));
        CHECK_TRUE(All(params + 8, 0, 28));
        CHECK_EQUAL(0xFF, params[36]);
        CHECK_TRUE(All(params + 37, 0, 3));
        CHECK_TRUE(All(params + 40, 0xFF, 16));
        CHECK_TRUE(All(params + 56, 0xFF, 6));
        CHECK_TRUE(All(params + 62, 0, 6));
    }

    TEST(JoinRequestTests, SetSsidParamsAreTheSsidThenAnyBss)
    {
        uint8_t params[JOIN_SSID_PARAMS_SIZE];
        const char ssid[] = "0123456789abcdef0123456789abcdef";

        CHECK_EQUAL(JOIN_SSID_PARAMS_SIZE, JoinWriteSsidParams(params, ssid, 32, nullptr));
        CHECK_EQUAL(32, Read32(params));
        CHECK_EQUAL(0, memcmp(params + 4, ssid, 32));
        CHECK_TRUE(All(params + 36, 0xFF, 6));
        CHECK_TRUE(All(params + 42, 0, 6));

        //  Longer than an SSID can be: cut at 32.

        CHECK_EQUAL(JOIN_SSID_PARAMS_SIZE, JoinWriteSsidParams(params, "0123456789abcdef0123456789abcdefXYZ", 35, nullptr));
        CHECK_EQUAL(32, Read32(params));
    }

    TEST(JoinRequestTests, ABssidNamedIsTheOneAskedFor)
    {
        const uint8_t bssid[6] = {0xAE, 0x8B, 0xA9, 0x1A, 0xAF, 0xF7};
        uint8_t params[JOIN_PARAMS_SIZE];
        uint8_t ssid_params[JOIN_SSID_PARAMS_SIZE];

        CHECK_EQUAL(JOIN_PARAMS_SIZE, JoinWriteParams(params, "home", 4, bssid));
        CHECK_EQUAL(0, memcmp(params + 56, bssid, 6));
        CHECK_TRUE(All(params + 62, 0, 6));
        CHECK_TRUE(All(params + 40, 0xFF, 16));

        CHECK_EQUAL(JOIN_SSID_PARAMS_SIZE, JoinWriteSsidParams(ssid_params, "home", 4, bssid));
        CHECK_EQUAL(0, memcmp(ssid_params + 36, bssid, 6));
        CHECK_TRUE(All(ssid_params + 42, 0, 6));
    }

    TEST(JoinRequestTests, PmkCarriesAPassphraseFlaggedAndAPskInHexUnflagged)
    {
        uint8_t pmk[JOIN_PMK_SIZE];

        CHECK_EQUAL(JOIN_PMK_SIZE, JoinWritePmk(pmk, "correct horse", 13));
        CHECK_EQUAL(13, Read16(pmk));
        CHECK_EQUAL(1, Read16(pmk + 2));
        CHECK_EQUAL(0, memcmp(pmk + 4, "correct horse", 13));
        CHECK_TRUE(All(pmk + 17, 0, JOIN_PMK_SIZE - 17));

        const char psk[] = "00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF";

        CHECK_EQUAL(JOIN_PMK_SIZE, JoinWritePmk(pmk, psk, 64));
        CHECK_EQUAL(64, Read16(pmk));
        CHECK_EQUAL(0, Read16(pmk + 2));
        CHECK_EQUAL(0, memcmp(pmk + 4, psk, 64));
        CHECK_TRUE(All(pmk + 68, 0, 2));
    }

    TEST(JoinRequestTests, PmkRefusesWhatWpa2DoesNotAllow)
    {
        uint8_t pmk[JOIN_PMK_SIZE];
        const char long_text[] = "0123456789012345678901234567890123456789012345678901234567890123456789";

        CHECK_EQUAL(0, JoinWritePmk(pmk, "short", 5));
        CHECK_EQUAL(0, JoinWritePmk(pmk, "1234567", 7));
        CHECK_EQUAL(JOIN_PMK_SIZE, JoinWritePmk(pmk, "12345678", 8));
        CHECK_EQUAL(JOIN_PMK_SIZE, JoinWritePmk(pmk, long_text, 63));
        CHECK_EQUAL(0, JoinWritePmk(pmk, "zz112233445566778899aabbccddeeff00112233445566778899aabbccddeeff", 64));
        CHECK_EQUAL(0, JoinWritePmk(pmk, long_text, 65));
        CHECK_EQUAL(0, JoinWritePmk(pmk, "tab\there!", 9));
        CHECK_EQUAL(0, JoinWritePmk(pmk, "del\x7Fhere!", 9));
    }

    TEST(JoinRequestTests, WsecAllowsTkipOnlyWhenOffered)
    {
        CHECK_EQUAL(JOIN_WSEC_AES, JoinWsec(0));
        CHECK_EQUAL(JOIN_WSEC_AES, JoinWsec(WIFI_SECURITY_CCMP));
        CHECK_EQUAL(JOIN_WSEC_AES | JOIN_WSEC_TKIP, JoinWsec(WIFI_SECURITY_CCMP | WIFI_SECURITY_TKIP));
        CHECK_EQUAL(JOIN_WSEC_AES | JOIN_WSEC_TKIP, JoinWsec(WIFI_SECURITY_TKIP));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(LinkJoinTests)
    {};
#pragma GCC diagnostic pop

    TEST(LinkJoinTests, AnOpenJoinIsUpOnceAssociatedWithTheLinkUpInEitherOrder)
    {
        Link link = Joining(0);

        CHECK_EQUAL(WIFI_LINK_JOINING, link.state);
        CHECK_EQUAL(1, link.join);

        Send(link, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_LINK_JOINING, link.state);
        CHECK_FALSE(link.changed);

        Send(link, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        CHECK_EQUAL(WIFI_LINK_UP, link.state);
        CHECK_EQUAL(WIFI_CAUSE_NONE, link.cause);
        CHECK_TRUE(link.changed);
        CHECK_EQUAL(EVENT_SET_SSID, link.event);
        CHECK_EQUAL(0, memcmp(link.bssid, AP, sizeof(AP)));
        CHECK_EQUAL(1, link.ups);

        Link other = Joining(0);

        Send(other, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        CHECK_EQUAL(WIFI_LINK_JOINING, other.state);
        Send(other, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_LINK_UP, other.state);
    }

    TEST(LinkJoinTests, ASecureJoinWaitsForTheSupplicantsKeys)
    {
        Link link = Joining(1);

        Send(link, EVENT_ASSOC, EVENT_STATUS_SUCCESS);
        Send(link, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(link, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_LINK_JOINING, link.state);

        //  A supplicant state on the way, with no reason, is no failure.

        Send(link, EVENT_PSK_SUP, 3, 0);
        CHECK_EQUAL(WIFI_LINK_JOINING, link.state);

        Send(link, EVENT_PSK_SUP, JOIN_SUPPLICANT_KEYED, 0);
        CHECK_EQUAL(WIFI_LINK_UP, link.state);
        CHECK_EQUAL(EVENT_PSK_SUP, link.event);
        CHECK_EQUAL(JOIN_SUPPLICANT_KEYED, link.supplicant_status);
    }

    TEST(LinkJoinTests, ANetworkNobodyAnswersForIsNotFound)
    {
        Link link = Joining(1);

        Send(link, EVENT_SET_SSID, EVENT_STATUS_NO_NETWORKS);
        CheckDown(link, WIFI_CAUSE_NOT_FOUND);
        CHECK_TRUE(link.abandon);
        CHECK_EQUAL(EVENT_STATUS_NO_NETWORKS, link.event_status);
    }

    TEST(LinkJoinTests, FailuresPastTheAssociationOfASecureJoinAreTheHandshakes)
    {
        //  The AP's deauthentication, reason 15: the 4-way handshake timed out.

        Link deauth = Joining(1);

        Send(deauth, EVENT_AUTH, EVENT_STATUS_SUCCESS);
        Send(deauth, EVENT_ASSOC, EVENT_STATUS_SUCCESS);
        Send(deauth, EVENT_DEAUTH_IND, 0, 15);
        CheckDown(deauth, WIFI_CAUSE_HANDSHAKE);
        CHECK_EQUAL(15, deauth.event_reason);

        Link supplicant = Joining(1);

        Send(supplicant, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(supplicant, EVENT_PSK_SUP, 5, 7);
        CheckDown(supplicant, WIFI_CAUSE_HANDSHAKE);
        CHECK_EQUAL(7, supplicant.supplicant_reason);

        Link link_down = Joining(1);

        Send(link_down, EVENT_REASSOC, EVENT_STATUS_SUCCESS);
        Send(link_down, EVENT_LINK, 0, 2, 0);
        CheckDown(link_down, WIFI_CAUSE_HANDSHAKE);

        Link set_ssid = Joining(1);

        Send(set_ssid, EVENT_ASSOC, EVENT_STATUS_SUCCESS);
        Send(set_ssid, EVENT_SET_SSID, EVENT_STATUS_FAIL);
        CheckDown(set_ssid, WIFI_CAUSE_HANDSHAKE);
    }

    TEST(LinkJoinTests, RefusalsAndOtherFailuresBeforeTheAssociation)
    {
        Link refused = Joining(0);

        Send(refused, EVENT_AUTH, EVENT_STATUS_FAIL);
        CHECK_EQUAL(WIFI_LINK_JOINING, refused.state);
        Send(refused, EVENT_SET_SSID, EVENT_STATUS_FAIL);
        CheckDown(refused, WIFI_CAUSE_REFUSED);

        Link assoc_refused = Joining(1);

        Send(assoc_refused, EVENT_ASSOC, EVENT_STATUS_FAIL);
        Send(assoc_refused, EVENT_DISASSOC, 0, 1);
        CheckDown(assoc_refused, WIFI_CAUSE_REFUSED);

        Link failed = Joining(0);

        Send(failed, EVENT_SET_SSID, EVENT_STATUS_TIMEOUT);
        CheckDown(failed, WIFI_CAUSE_FAILED);

        //  An open join past its association is no handshake failure.

        Link open = Joining(0);

        Send(open, EVENT_ASSOC, EVENT_STATUS_SUCCESS);
        Send(open, EVENT_DEAUTH_IND, 0, 3);
        CheckDown(open, WIFI_CAUSE_FAILED);
    }

    TEST(LinkJoinTests, AJoinThatNeverFinishesTimesOut)
    {
        Link nothing = Joining(1);

        for (uint32_t i = 0; i + 1 < LINK_JOIN_POLLS; i++)
        {
            LinkPoll(&nothing);
        }

        CHECK_EQUAL(WIFI_LINK_JOINING, nothing.state);
        LinkPoll(&nothing);
        CheckDown(nothing, WIFI_CAUSE_TIMED_OUT);
        CHECK_TRUE(nothing.abandon);
        CHECK_EQUAL(0, nothing.event);

        //  Associated with the link up, but never keyed.

        Link unkeyed = Joining(1);

        Send(unkeyed, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(unkeyed, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);

        for (uint32_t i = 0; i < LINK_JOIN_POLLS; i++)
        {
            LinkPoll(&unkeyed);
        }

        CheckDown(unkeyed, WIFI_CAUSE_HANDSHAKE);

        //  Polls don't touch a link that is up.

        Link up = Joining(0);

        Send(up, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(up, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);

        for (uint32_t i = 0; i < 2 * LINK_JOIN_POLLS; i++)
        {
            LinkPoll(&up);
        }

        CHECK_EQUAL(WIFI_LINK_UP, up.state);
    }

    TEST(LinkJoinTests, ALinkUpIsLostToADeauthADisassociationOrTheLinkGoingDown)
    {
        const uint32_t losses[] = {EVENT_DEAUTH, EVENT_DEAUTH_IND, EVENT_DISASSOC, EVENT_DISASSOC_IND, EVENT_LINK};

        for (const uint32_t type : losses)
        {
            Link link = Joining(1);

            Send(link, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
            Send(link, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
            Send(link, EVENT_PSK_SUP, JOIN_SUPPLICANT_KEYED);
            CHECK_EQUAL(WIFI_LINK_UP, link.state);

            link.changed = 0;
            Send(link, type, 0, 4, 0);
            CheckDown(link, WIFI_CAUSE_LOST);
            CHECK_EQUAL(type, link.event);
            CHECK_EQUAL(4, link.event_reason);
            CHECK_EQUAL(1, link.losses);
            CHECK_FALSE(link.abandon);
        }
    }

    TEST(LinkJoinTests, ALostLinkComesBackWhenTheFirmwareReconnectsByItself)
    {
        Link link = Joining(1);

        Send(link, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(link, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        Send(link, EVENT_PSK_SUP, JOIN_SUPPLICANT_KEYED);
        Send(link, EVENT_DISASSOC_IND, 0, 8);
        CHECK_EQUAL(WIFI_LINK_DOWN, link.state);

        link.changed = 0;
        Send(link, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_LINK_DOWN, link.state);
        CHECK_FALSE(link.changed);

        Send(link, EVENT_PSK_SUP, JOIN_SUPPLICANT_KEYED);
        CHECK_EQUAL(WIFI_LINK_UP, link.state);
        CHECK_TRUE(link.changed);
        CHECK_EQUAL(2, link.ups);
        CHECK_EQUAL(1, link.join);
    }

    TEST(LinkJoinTests, EventsAreIgnoredWithNoJoinAfterAFailureAndAfterLeaving)
    {
        Link idle;

        memset(&idle, 0, sizeof(idle));
        Send(idle, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(idle, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_LINK_DOWN, idle.state);
        CHECK_FALSE(idle.changed);

        Link failed = Joining(0);

        Send(failed, EVENT_SET_SSID, EVENT_STATUS_NO_NETWORKS);
        failed.changed = 0;
        Send(failed, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(failed, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_LINK_DOWN, failed.state);
        CHECK_FALSE(failed.changed);

        Link left = Joining(0);

        Send(left, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(left, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        left.changed = 0;
        LinkLeave(&left);
        CheckDown(left, WIFI_CAUSE_LEFT);
        CHECK_FALSE(left.abandon);

        left.changed = 0;
        Send(left, EVENT_DISASSOC, 0, 3);
        Send(left, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_CAUSE_LEFT, left.cause);
        CHECK_FALSE(left.changed);
    }

    TEST(LinkJoinTests, AnOpenJoinIgnoresTheSupplicant)
    {
        Link link = Joining(0);

        Send(link, EVENT_PSK_SUP, 0, 14);
        CHECK_EQUAL(WIFI_LINK_JOINING, link.state);
        CHECK_EQUAL(0, link.supplicant_reason);

        Send(link, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(link, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        CHECK_EQUAL(WIFI_LINK_UP, link.state);
    }

    TEST(LinkJoinTests, AJoinFromALinkUpIgnoresTheOldBssidsPartingEvents)
    {
        const uint8_t next[6] = {0x02, 0x66, 0x77, 0x88, 0x99, 0xAA};
        Link link = Joining(1);

        Send(link, EVENT_SET_SSID, EVENT_STATUS_SUCCESS);
        Send(link, EVENT_LINK, 0, 0, EVENT_FLAG_LINK_UP);
        Send(link, EVENT_PSK_SUP, JOIN_SUPPLICANT_KEYED, 0);
        CHECK_EQUAL(WIFI_LINK_UP, link.state);

        LinkDepart(&link);
        CHECK_EQUAL(WIFI_LINK_DOWN, link.state);
        CHECK_EQUAL(WIFI_CAUSE_LEFT, link.cause);
        LinkJoin(&link, 0);

        Send(link, EVENT_DISASSOC, 0, 8);
        Send(link, EVENT_LINK, 0, 0, 0);
        Send(link, EVENT_PSK_SUP, 0, 14);
        Send(link, EVENT_DEAUTH, 0, 3);
        CHECK_EQUAL(WIFI_LINK_JOINING, link.state);

        Event event = MakeEvent(EVENT_AUTH, EVENT_STATUS_SUCCESS);

        memcpy(event.address, next, sizeof(next));
        LinkEvent(&link, &event);
        event.type = EVENT_SET_SSID;
        LinkEvent(&link, &event);
        event.type = EVENT_LINK;
        event.flags = EVENT_FLAG_LINK_UP;
        LinkEvent(&link, &event);
        CHECK_EQUAL(WIFI_LINK_UP, link.state);
        CHECK_EQUAL(0, memcmp(link.bssid, next, sizeof(next)));

        //  Once the join has heard from its own network, the old BSSID's events count again: here, a join back to it.

        LinkDepart(&link);
        LinkJoin(&link, 0);
        event.type = EVENT_AUTH;
        event.flags = 0;
        LinkEvent(&link, &event);
        event.type = EVENT_DISASSOC;
        event.reason = 8;
        LinkEvent(&link, &event);
        CheckDown(link, WIFI_CAUSE_FAILED);
    }

    TEST(LinkJoinTests, DepartingFromNoLinkOrABssidUnknownIgnoresNothing)
    {
        Link link;

        memset(&link, 0, sizeof(link));
        LinkDepart(&link);
        CHECK_EQUAL(WIFI_CAUSE_NONE, link.cause);
        CHECK_FALSE(link.departing);

        link = Joining(0);
        LinkDepart(&link);
        CHECK_FALSE(link.departing);
        LinkJoin(&link, 0);
        Send(link, EVENT_DISASSOC, 0, 8);
        CheckDown(link, WIFI_CAUSE_FAILED);
    }

    TEST(LinkJoinTests, EachJoinStartsAfreshWithTheNextNumber)
    {
        Link link = Joining(1);

        Send(link, EVENT_SET_SSID, EVENT_STATUS_NO_NETWORKS);
        Send(link, EVENT_PSK_SUP, 5, 9);
        LinkJoin(&link, 0);

        CHECK_EQUAL(2, link.join);
        CHECK_EQUAL(WIFI_LINK_JOINING, link.state);
        CHECK_EQUAL(WIFI_CAUSE_NONE, link.cause);
        CHECK_FALSE(link.abandon);
        CHECK_FALSE(link.secure);
        CHECK_EQUAL(0, link.supplicant_reason);
        CHECK_TRUE(All(link.bssid, 0, 6));
    }

    TEST(LinkJoinTests, RandomEventsLeaveTheLinkConsistent)
    {
        const uint32_t types[] = {EVENT_SET_SSID, EVENT_AUTH,     EVENT_DEAUTH,       EVENT_DEAUTH_IND, EVENT_ASSOC,        EVENT_REASSOC,
                                  EVENT_DISASSOC, EVENT_DISASSOC_IND, EVENT_LINK,     EVENT_PSK_SUP,    EVENT_ESCAN_RESULT, 99};
        Link link;
        uint32_t ups = 0;
        uint32_t losses = 0;
        uint32_t seen_up = 0;

        memset(&link, 0, sizeof(link));

        for (uint32_t round = 0; round < 100000; round++)
        {
            const uint32_t action = NextRandom() % 100;

            if (action < 3)
            {
                LinkJoin(&link, static_cast<int>(NextRandom() & 1));
            }
            else if (action < 4)
            {
                LinkLeave(&link);
            }
            else if (action < 5)
            {
                LinkDepart(&link);
            }
            else if (action < 20)
            {
                LinkPoll(&link);
            }
            else
            {
                const uint32_t status = ((NextRandom() & 3) == 0) ? NextRandom() % 10 : 0;
                const uint32_t reason = ((NextRandom() & 3) == 0) ? NextRandom() % 20 : 0;

                Send(link, types[NextRandom() % (sizeof(types) / sizeof(types[0]))], ((NextRandom() & 7) == 0) ? JOIN_SUPPLICANT_KEYED : status,
                     reason, static_cast<uint16_t>(NextRandom() & 1));
            }

            CHECK(link.state <= WIFI_LINK_UP);
            CHECK(link.cause <= WIFI_CAUSE_LAST);
            CHECK((link.state == WIFI_LINK_DOWN) || (link.cause == WIFI_CAUSE_NONE));
            CHECK(!link.abandon || (link.state == WIFI_LINK_DOWN));
            CHECK(link.ups >= ups);
            CHECK(link.losses >= losses);
            CHECK(link.losses <= link.ups);

            seen_up += (link.state == WIFI_LINK_UP) ? 1 : 0;
            ups = link.ups;
            losses = link.losses;
            link.changed = 0;
        }

        CHECK(seen_up > 0);
        CHECK(losses > 0);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(WiFiPassphraseTests)
    {};
#pragma GCC diagnostic pop

    TEST(WiFiPassphraseTests, EightToSixtyThreePrintableCharactersOrSixtyFourHexDigits)
    {
        const char long_text[] = "0123456789012345678901234567890123456789012345678901234567890123456789";

        CHECK_TRUE(ValidWiFiPassphrase("12345678", 8));
        CHECK_TRUE(ValidWiFiPassphrase("with spaces ~!", 14));
        CHECK_TRUE(ValidWiFiPassphrase(long_text, 63));
        CHECK_TRUE(ValidWiFiPassphrase("00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF", 64));

        CHECK_FALSE(ValidWiFiPassphrase("1234567", 7));
        CHECK_FALSE(ValidWiFiPassphrase("", 0));
        CHECK_FALSE(ValidWiFiPassphrase(nullptr, 8));
        CHECK_FALSE(ValidWiFiPassphrase("g0112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF", 64));
        CHECK_FALSE(ValidWiFiPassphrase(long_text, 65));
        CHECK_FALSE(ValidWiFiPassphrase("new\nline!", 9));
        CHECK_FALSE(ValidWiFiPassphrase("caf\xC3\xA9 latte", 11));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ChooseWiFiJoinTests)
    {};
#pragma GCC diagnostic pop

    TEST(ChooseWiFiJoinTests, OpenAndWpa2NetworksAreJoinedWithTheRightCredentials)
    {
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::JOIN), static_cast<int>(Choose(0, false)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::OPEN_NETWORK), static_cast<int>(Choose(0, true)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::JOIN), static_cast<int>(Choose(WPA2_PSK, true)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::NEEDS_PASSPHRASE), static_cast<int>(Choose(WPA2_PSK, false)));

        //  WPA/WPA2 mixed mode and WPA2/WPA3 transition networks take WPA2.

        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::JOIN), static_cast<int>(Choose(WPA2_PSK | WIFI_SECURITY_WPA | WIFI_SECURITY_TKIP, true)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::JOIN), static_cast<int>(Choose(WPA2_PSK | WIFI_SECURITY_SAE, true)));

        const WiFiScanEntry mixed = Entry("net", WPA2_PSK | WIFI_SECURITY_TKIP);
        const WiFiJoinChoice choice = ChooseWiFiJoin(&mixed, 1, "net", 3, true);

        CHECK_EQUAL(WIFI_JOIN_WPA2_PSK, choice.security);
        CHECK_EQUAL(WIFI_SECURITY_CCMP | WIFI_SECURITY_TKIP, choice.ciphers);

        const WiFiScanEntry open = Entry("net", 0);

        CHECK_EQUAL(WIFI_JOIN_OPEN, ChooseWiFiJoin(&open, 1, "net", 3, false).security);
    }

    TEST(ChooseWiFiJoinTests, SecurityTheFirmwareSupplicantCantDoIsNamed)
    {
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::WEP), static_cast<int>(Choose(WIFI_SECURITY_PRIVACY, false)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::WPA_ONLY),
                    static_cast<int>(Choose(WIFI_SECURITY_PRIVACY | WIFI_SECURITY_WPA | WIFI_SECURITY_PSK | WIFI_SECURITY_TKIP, true)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::WPA3_ONLY),
                    static_cast<int>(Choose(WIFI_SECURITY_RSN | WIFI_SECURITY_SAE | WIFI_SECURITY_CCMP, true)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::ENTERPRISE),
                    static_cast<int>(Choose(WIFI_SECURITY_RSN | WIFI_SECURITY_EAP | WIFI_SECURITY_CCMP, true)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::OWE), static_cast<int>(Choose(WIFI_SECURITY_RSN | WIFI_SECURITY_OWE, false)));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::OTHER), static_cast<int>(Choose(WIFI_SECURITY_RSN | WIFI_SECURITY_CCMP, true)));
    }

    TEST(ChooseWiFiJoinTests, TheStrongestEntryWithExactlyTheSsidDecides)
    {
        const WiFiScanEntry entries[] = {Entry("network", 0, -30), Entry("net", WIFI_SECURITY_PRIVACY, -40), Entry("net", WPA2_PSK, -60),
                                         Entry("Net", 0, -70)};

        const WiFiJoinChoice choice = ChooseWiFiJoin(entries, 4, "net", 3, false);

        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::WEP), static_cast<int>(choice.result));
        CHECK_EQUAL(1, choice.entry);

        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::NOT_FOUND), static_cast<int>(ChooseWiFiJoin(entries, 4, "ne", 2, false).result));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::NOT_FOUND), static_cast<int>(ChooseWiFiJoin(entries, 0, "net", 3, false).result));
        CHECK_EQUAL(3, ChooseWiFiJoin(entries, 4, "Net", 3, false).entry);
    }

    TEST(ChooseWiFiJoinTests, ARequiredBandTakesOnlyThatBand)
    {
        const WiFiScanEntry entries[] = {Entry("net", WPA2_PSK, -40, WIFI_BAND_2G), Entry("other", 0, -50, WIFI_BAND_5G),
                                         Entry("net", 0, -60, WIFI_BAND_5G), Entry("net", WPA2_PSK, -70, WIFI_BAND_5G)};

        const WiFiJoinChoice five = ChooseWiFiJoin(entries, 4, "net", 3, false, WIFI_BAND_5G, true);

        CHECK_EQUAL(2, five.entry);
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::JOIN), static_cast<int>(five.result));
        CHECK_EQUAL(0, ChooseWiFiJoin(entries, 4, "net", 3, true, WIFI_BAND_2G, true).entry);

        //  On the other band only, or nowhere.

        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::NOT_ON_BAND),
                    static_cast<int>(ChooseWiFiJoin(entries, 4, "other", 5, false, WIFI_BAND_2G, true).result));
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::NOT_FOUND),
                    static_cast<int>(ChooseWiFiJoin(entries, 4, "absent", 6, false, WIFI_BAND_5G, true).result));
    }

    TEST(ChooseWiFiJoinTests, APreferredBandIsTakenWhenThereAndTheStrongestOtherwise)
    {
        const WiFiScanEntry entries[] = {Entry("net", WPA2_PSK, -40, WIFI_BAND_2G), Entry("net", WPA2_PSK, -65, WIFI_BAND_5G),
                                         Entry("only", 0, -50, WIFI_BAND_2G)};

        CHECK_EQUAL(1, ChooseWiFiJoin(entries, 3, "net", 3, true, WIFI_BAND_5G, false).entry);
        CHECK_EQUAL(0, ChooseWiFiJoin(entries, 3, "net", 3, true, 0, false).entry);

        const WiFiJoinChoice fallback = ChooseWiFiJoin(entries, 3, "only", 4, false, WIFI_BAND_5G, false);

        CHECK_EQUAL(2, fallback.entry);
        CHECK_EQUAL(static_cast<int>(WiFiJoinChoiceResult::JOIN), static_cast<int>(fallback.result));
    }

    TEST(ChooseWiFiJoinTests, BandsAreNamedByTheirFrequencyOrAny)
    {
        uint32_t band = 99;

        CHECK_TRUE(ParseWiFiBand("2.4", 3, band));
        CHECK_EQUAL(WIFI_BAND_2G, band);
        CHECK_TRUE(ParseWiFiBand("2.4GHz", 6, band));
        CHECK_EQUAL(WIFI_BAND_2G, band);
        CHECK_TRUE(ParseWiFiBand("5", 1, band));
        CHECK_EQUAL(WIFI_BAND_5G, band);
        CHECK_TRUE(ParseWiFiBand("5ghz", 4, band));
        CHECK_EQUAL(WIFI_BAND_5G, band);
        CHECK_TRUE(ParseWiFiBand("2.4 GHz", 7, band));
        CHECK_EQUAL(WIFI_BAND_2G, band);
        CHECK_TRUE(ParseWiFiBand("ANY", 3, band));
        CHECK_EQUAL(0, band);

        band = 99;
        CHECK_FALSE(ParseWiFiBand("", 0, band));
        CHECK_FALSE(ParseWiFiBand("6", 1, band));
        CHECK_FALSE(ParseWiFiBand("2", 1, band));
        CHECK_FALSE(ParseWiFiBand("ghz", 3, band));
        CHECK_FALSE(ParseWiFiBand("5ghzz", 5, band));
        CHECK_FALSE(ParseWiFiBand("2.45", 4, band));
        CHECK_FALSE(ParseWiFiBand(" GHz", 4, band));
        CHECK_EQUAL(99, band);
    }

    TEST(ChooseWiFiJoinTests, EveryResultAndCauseHasAPhrase)
    {
        for (uint32_t result = static_cast<uint32_t>(WiFiJoinChoiceResult::NOT_FOUND); result <= static_cast<uint32_t>(WiFiJoinChoiceResult::OTHER);
             result++)
        {
            STRCMP_CONTAINS("network", ToString(static_cast<WiFiJoinChoiceResult>(result)));
        }

        for (uint32_t cause = 0; cause <= WIFI_CAUSE_LAST; cause++)
        {
            CHECK(strncmp(WiFiLinkCauseName(cause), "an unknown cause", 32) != 0);
        }

        STRCMP_EQUAL("an unknown cause", WiFiLinkCauseName(WIFI_CAUSE_LAST + 1));
        STRCMP_CONTAINS("passphrase", WiFiLinkCauseName(WIFI_CAUSE_HANDSHAKE));
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(WiFiConfigTests)
    {};
#pragma GCC diagnostic pop

    TEST(WiFiConfigTests, ReadsTheSsidPassphraseAndCountry)
    {
        WiFiConfig config;

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS),
                    static_cast<int>(Parse("# home\r\n\r\n  ssid = My Network\r\npassphrase=secret-words\r\ncountry = gb\r\n", config)));
        CHECK_EQUAL(10, config.ssid_length);
        CHECK_EQUAL(0, memcmp(config.ssid, "My Network", 10));
        CHECK_EQUAL(12, config.passphrase_length);
        CHECK_EQUAL(0, memcmp(config.passphrase, "secret-words", 12));
        STRCMP_EQUAL("GB", config.country);
    }

    TEST(WiFiConfigTests, QuotesKeepSpacesAndAnEqualsSignIsPartOfTheValue)
    {
        WiFiConfig config;

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("ssid=\" padded \"\npassphrase = a=b=c=d=e\n", config)));
        CHECK_EQUAL(8, config.ssid_length);
        CHECK_EQUAL(0, memcmp(config.ssid, " padded ", 8));
        CHECK_EQUAL(9, config.passphrase_length);
        CHECK_EQUAL(0, memcmp(config.passphrase, "a=b=c=d=e", 9));
    }

    TEST(WiFiConfigTests, AnOpenNetworkHasNoPassphraseAndNoCountryIsTheFirmwaresDefault)
    {
        WiFiConfig config;

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("ssid=cafe", config)));
        CHECK_EQUAL(0, config.passphrase_length);
        STRCMP_EQUAL("", config.country);

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("ssid=cafe\npassphrase=\ncountry=\n", config)));
        CHECK_EQUAL(0, config.passphrase_length);

        //  A later line wins.

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("ssid=first\nssid=second\n", config)));
        CHECK_EQUAL(0, memcmp(config.ssid, "second", 6));
    }

    TEST(WiFiConfigTests, ErrorsNameTheirLine)
    {
        WiFiConfig config;

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::NO_SSID), static_cast<int>(Parse("", config)));
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::NO_SSID), static_cast<int>(Parse("# nothing\npassphrase=12345678\n", config)));

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_LINE), static_cast<int>(Parse("ssid=x\njust words\n", config)));
        CHECK_EQUAL(2, config.line);
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_LINE), static_cast<int>(Parse("\n\nchannel=6\n", config)));
        CHECK_EQUAL(3, config.line);
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_LINE), static_cast<int>(Parse("=x\n", config)));

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_SSID), static_cast<int>(Parse("ssid=\n", config)));
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_SSID), static_cast<int>(Parse("ssid=0123456789abcdef0123456789abcdefX\n", config)));
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_PASSPHRASE), static_cast<int>(Parse("ssid=x\npassphrase=short\n", config)));
        CHECK_EQUAL(2, config.line);
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_COUNTRY), static_cast<int>(Parse("country=GBR\nssid=x\n", config)));
        CHECK_EQUAL(1, config.line);
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_COUNTRY), static_cast<int>(Parse("country=G1\n", config)));

        STRCMP_CONTAINS("passphrase", ToString(WiFiConfigResult::BAD_PASSPHRASE));
    }

    TEST(WiFiConfigTests, ABandIsPreferredByItsFrequencyAndNoneByDefault)
    {
        WiFiConfig config;

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("ssid=x\n", config)));
        CHECK_EQUAL(0, config.band);
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("ssid=x\nband = 5 GHz\n", config)));
        CHECK_EQUAL(WIFI_BAND_5G, config.band);
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("band=2.4ghz\nssid=x\n", config)));
        CHECK_EQUAL(WIFI_BAND_2G, config.band);
        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::SUCCESS), static_cast<int>(Parse("ssid=x\nband=any\n", config)));
        CHECK_EQUAL(0, config.band);

        CHECK_EQUAL(static_cast<int>(WiFiConfigResult::BAD_BAND), static_cast<int>(Parse("ssid=x\nband=6\n", config)));
        CHECK_EQUAL(2, config.line);
        STRCMP_CONTAINS("band", ToString(WiFiConfigResult::BAD_BAND));
    }
} // namespace
