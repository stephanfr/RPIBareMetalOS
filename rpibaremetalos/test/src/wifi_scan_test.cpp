// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The WiFi driver's event and scan parsing is pure C in the user tree, compiled here as it is; the kernel's handling
//      of the entries it returns is in devices/wifi_scan.h.

#include "../../userland/drivers/wifi/events.c"
#include "../../userland/drivers/wifi/scan.c"

#include "devices/wifi_scan.h"

#include <string.h>

namespace
{
    uint64_t random_state = 0x9E3779B97F4A7C15ULL;

    uint32_t NextRandom()
    {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 7;
        random_state ^= random_state << 17;

        return static_cast<uint32_t>(random_state);
    }

    uint32_t Read32(const uint8_t *at)
    {
        return static_cast<uint32_t>(at[0]) | (static_cast<uint32_t>(at[1]) << 8) | (static_cast<uint32_t>(at[2]) << 16) |
               (static_cast<uint32_t>(at[3]) << 24);
    }

    void Write16(uint8_t *at, uint16_t value)
    {
        at[0] = static_cast<uint8_t>(value);
        at[1] = static_cast<uint8_t>(value >> 8);
    }

    void Write32(uint8_t *at, uint32_t value)
    {
        Write16(at, static_cast<uint16_t>(value));
        Write16(at + 2, static_cast<uint16_t>(value >> 16));
    }

    void WriteBig32(uint8_t *at, uint32_t value)
    {
        at[0] = static_cast<uint8_t>(value >> 24);
        at[1] = static_cast<uint8_t>(value >> 16);
        at[2] = static_cast<uint8_t>(value >> 8);
        at[3] = static_cast<uint8_t>(value);
    }

    //  An event frame as the firmware sends it, with 'data_length' bytes of data after the header.

    uint32_t MakeEvent(uint8_t *out, uint32_t type, uint32_t status, uint32_t data_length)
    {
        memset(out, 0, EVENT_HEADER_SIZE);
        out[12] = 0x88;
        out[13] = 0x6C;
        out[19] = 0x00;
        out[20] = 0x10;
        out[21] = 0x18;
        out[23] = 1;
        out[26] = 0x00;
        out[27] = 0x01;                 //  flags 1
        WriteBig32(out + 28, type);
        WriteBig32(out + 32, status);
        WriteBig32(out + 36, 7);        //  reason
        WriteBig32(out + 44, data_length);

        for (uint32_t i = 0; i < 6; i++)
        {
            out[48 + i] = static_cast<uint8_t>(0xA0 + i);
        }

        return EVENT_HEADER_SIZE + data_length;
    }

    struct Bss
    {
        uint8_t last_bssid_byte = 1;
        const char *ssid = "net";
        int16_t rssi = -50;
        uint16_t chanspec = 6 | (2 << 11);      //  d11ac, 2.4 GHz channel 6, 20 MHz
        uint8_t control_channel = 0;
        uint16_t capability = 0;
        const uint8_t *elements = nullptr;
        uint32_t elements_length = 0;
    };

    uint32_t MakeBss(uint8_t *out, const Bss &bss)
    {
        const uint32_t ssid_length = static_cast<uint32_t>(strnlen(bss.ssid, 64));
        const uint32_t length = SCAN_BSS_INFO_SIZE + bss.elements_length;

        memset(out, 0, length);
        Write32(out, 109);
        Write32(out + 4, length);

        for (uint32_t i = 0; i < 5; i++)
        {
            out[8 + i] = static_cast<uint8_t>(0x10 + i);
        }

        out[13] = bss.last_bssid_byte;
        Write16(out + 16, bss.capability);
        out[18] = static_cast<uint8_t>(ssid_length);
        memcpy(out + 19, bss.ssid, (ssid_length < 32) ? ssid_length : 32);
        Write16(out + 72, bss.chanspec);
        Write16(out + 78, static_cast<uint16_t>(bss.rssi));
        out[80] = static_cast<uint8_t>(-92);
        out[88] = bss.control_channel;
        Write16(out + 116, SCAN_BSS_INFO_SIZE);
        Write32(out + 120, bss.elements_length);

        if (bss.elements_length > 0)
        {
            memcpy(out + SCAN_BSS_INFO_SIZE, bss.elements, bss.elements_length);
        }

        return length;
    }

    //  An escan results payload holding the given records.

    uint32_t MakeResults(uint8_t *out, uint16_t sync_id, const Bss *records, uint32_t count)
    {
        uint32_t length = 12;

        for (uint32_t i = 0; i < count; i++)
        {
            length += MakeBss(out + length, records[i]);
        }

        Write32(out, length);
        Write32(out + 4, 109);
        Write16(out + 8, sync_id);
        Write16(out + 10, static_cast<uint16_t>(count));

        return length;
    }

    WiFiScanEntry Entry(uint8_t last_bssid_byte, int16_t rssi, const char *ssid = "net")
    {
        WiFiScanEntry entry;

        memset(&entry, 0, sizeof(entry));
        entry.bssid[5] = last_bssid_byte;
        entry.rssi = rssi;
        entry.ssid_length = static_cast<uint8_t>(strnlen(ssid, WIFI_SSID_LENGTH));
        memcpy(entry.ssid, ssid, entry.ssid_length);

        return entry;
    }

    const uint8_t RSN_PSK_CCMP[] = {48, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 2, 0x0C, 0};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(WiFiEventTests)
    {
        uint8_t frame[256];
        Event event;
    };

    TEST_GROUP(EscanRequestTests)
    {
        uint8_t request[SCAN_REQUEST_MAX + 16];
    };

    TEST_GROUP(ChanspecTests)
    {
        uint8_t channel = 0;
        uint8_t band = 0;
        uint8_t bandwidth = 0;
    };

    TEST_GROUP(ScanSecurityTests)
    {};

    TEST_GROUP(BssInfoTests)
    {
        uint8_t record[512];
        WiFiScanEntry entry;
    };

    TEST_GROUP(ScanTableTests)
    {
        ScanTable table;

        void setup() override
        {
            ScanTableClear(&table);
        }
    };

    TEST_GROUP(EscanResultsTests)
    {
        uint8_t results[2048];
        ScanTable table;

        void setup() override
        {
            ScanTableClear(&table);
        }
    };

    TEST_GROUP(KernelScanEntryTests)
    {};
#pragma GCC diagnostic pop

    TEST(WiFiEventTests, ParsesTheMessageFieldsBigEndian)
    {
        const uint32_t length = MakeEvent(frame, EVENT_ESCAN_RESULT, EVENT_STATUS_PARTIAL, 20);

        CHECK_EQUAL(EVENT_OK, EventParse(frame, length, &event));
        CHECK_EQUAL(EVENT_ESCAN_RESULT, event.type);
        CHECK_EQUAL(EVENT_STATUS_PARTIAL, event.status);
        CHECK_EQUAL(7, event.reason);
        CHECK_EQUAL(1, event.flags);
        CHECK_EQUAL(0xA0, event.address[0]);
        CHECK_EQUAL(0xA5, event.address[5]);
        POINTERS_EQUAL(frame + EVENT_HEADER_SIZE, event.data);
        CHECK_EQUAL(20, event.data_length);
    }

    TEST(WiFiEventTests, OtherFramesAreNotEvents)
    {
        const uint32_t length = MakeEvent(frame, EVENT_LINK, 0, 0);

        frame[13] = 0x6D;
        CHECK_EQUAL(EVENT_NOT_AN_EVENT, EventParse(frame, length, &event));
        frame[13] = 0x6C;
        frame[21] = 0x19;
        CHECK_EQUAL(EVENT_NOT_AN_EVENT, EventParse(frame, length, &event));
        frame[21] = 0x18;
        frame[23] = 2;
        CHECK_EQUAL(EVENT_NOT_AN_EVENT, EventParse(frame, length, &event));
        frame[23] = 1;
        CHECK_EQUAL(EVENT_OK, EventParse(frame, length, &event));
    }

    TEST(WiFiEventTests, DataMustFitTheFrame)
    {
        const uint32_t length = MakeEvent(frame, EVENT_ESCAN_RESULT, 0, 30);

        CHECK_EQUAL(EVENT_MALFORMED, EventParse(frame, EVENT_HEADER_SIZE - 1, &event));
        CHECK_EQUAL(EVENT_MALFORMED, EventParse(frame, length - 1, &event));
        CHECK_EQUAL(EVENT_OK, EventParse(frame, length, &event));
        CHECK_EQUAL(EVENT_OK, EventParse(frame, length + 10, &event));
        CHECK_EQUAL(30, event.data_length);

        WriteBig32(frame + 44, 0xFFFFFFFFu);
        CHECK_EQUAL(EVENT_MALFORMED, EventParse(frame, sizeof(frame), &event));
    }

    TEST(WiFiEventTests, MaskSetsOneBitPerEvent)
    {
        uint8_t mask[EVENT_MASK_LENGTH];

        memset(mask, 0, sizeof(mask));
        EventMaskEnable(mask, EVENT_ESCAN_RESULT);
        EventMaskEnable(mask, EVENT_SET_SSID);
        EventMaskEnable(mask, EVENT_MASK_LENGTH * 8);

        CHECK_EQUAL(0x20, mask[8]);
        CHECK_EQUAL(0x01, mask[0]);

        uint32_t bits = 0;

        for (uint32_t i = 0; i < EVENT_MASK_LENGTH; i++)
        {
            for (uint8_t byte = mask[i]; byte != 0; byte &= static_cast<uint8_t>(byte - 1))
            {
                bits++;
            }
        }

        CHECK_EQUAL(2, bits);
    }

    TEST(EscanRequestTests, WildcardScanHasTheVersionOneLayout)
    {
        const uint32_t length = ScanWriteRequest(request, sizeof(request), 0x1234, nullptr, 0);

        CHECK_EQUAL(SCAN_REQUEST_SIZE, length);
        CHECK_EQUAL(1, Read32(request));
        CHECK_EQUAL(1, request[4] | (request[5] << 8));
        CHECK_EQUAL(0x1234, request[6] | (request[7] << 8));
        CHECK_EQUAL(0, Read32(request + 8));

        for (uint32_t i = 44; i < 50; i++)
        {
            CHECK_EQUAL(0xFF, request[i]);
        }

        CHECK_EQUAL(2, request[50]);
        CHECK_EQUAL(0, request[51]);

        for (uint32_t i = 52; i < 68; i += 4)
        {
            CHECK_EQUAL(0xFFFFFFFFu, Read32(request + i));
        }

        CHECK_EQUAL(0, Read32(request + 68));
    }

    TEST(EscanRequestTests, NamedScanListsTheWildcardThenTheName)
    {
        const uint32_t length = ScanWriteRequest(request, sizeof(request), 7, "hidden net", 10);

        CHECK_EQUAL(SCAN_REQUEST_SIZE + 72, length);
        CHECK_EQUAL(2u << 16, Read32(request + 68));
        CHECK_EQUAL(0, Read32(request + 72));
        CHECK_EQUAL(10, Read32(request + 108));
        CHECK_EQUAL(0, memcmp(request + 112, "hidden net", 10));
        CHECK_EQUAL(0, request[122]);
    }

    TEST(EscanRequestTests, RefusesAnOverlongNameOrASmallBuffer)
    {
        CHECK_EQUAL(0, ScanWriteRequest(request, sizeof(request), 1, "0123456789012345678901234567890123", 33));
        CHECK_EQUAL(0, ScanWriteRequest(request, SCAN_REQUEST_SIZE - 1, 1, nullptr, 0));
        CHECK_EQUAL(0, ScanWriteRequest(request, SCAN_REQUEST_SIZE + 71, 1, "x", 1));
        CHECK_EQUAL(SCAN_REQUEST_SIZE, ScanWriteRequest(request, SCAN_REQUEST_SIZE, 1, nullptr, 0));
        CHECK_EQUAL(SCAN_REQUEST_MAX, ScanWriteRequest(request, SCAN_REQUEST_MAX, 1, "0123456789012345678901234567890", 32));
    }

    TEST(ChanspecTests, D11acTwentyMegahertzIsTheChannelItself)
    {
        ScanDecodeChanspec(6 | (2 << 11), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
        CHECK_EQUAL(6, channel);
        CHECK_EQUAL(WIFI_BAND_2G, band);
        CHECK_EQUAL(20, bandwidth);

        ScanDecodeChanspec(149 | (2 << 11) | (3 << 14), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
        CHECK_EQUAL(149, channel);
        CHECK_EQUAL(WIFI_BAND_5G, band);
    }

    TEST(ChanspecTests, D11acSidebandsCountUpFromTheBlocksLowestChannel)
    {
        for (uint16_t sideband = 0; sideband < 2; sideband++)
        {
            ScanDecodeChanspec(38 | (sideband << 8) | (3 << 11) | (3 << 14), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
            CHECK_EQUAL(36 + 4 * sideband, channel);
            CHECK_EQUAL(40, bandwidth);
        }

        for (uint16_t sideband = 0; sideband < 4; sideband++)
        {
            ScanDecodeChanspec(42 | (sideband << 8) | (4 << 11) | (3 << 14), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
            CHECK_EQUAL(36 + 4 * sideband, channel);
            CHECK_EQUAL(80, bandwidth);
        }

        for (uint16_t sideband = 0; sideband < 8; sideband++)
        {
            ScanDecodeChanspec(50 | (sideband << 8) | (5 << 11) | (3 << 14), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
            CHECK_EQUAL(36 + 4 * sideband, channel);
            CHECK_EQUAL(160, bandwidth);
        }
    }

    TEST(ChanspecTests, ImpossibleSidebandsAndWidthsKeepTheCenter)
    {
        ScanDecodeChanspec(38 | (2 << 8) | (3 << 11) | (3 << 14), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
        CHECK_EQUAL(38, channel);

        ScanDecodeChanspec(1 | (3 << 8) | (4 << 11), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
        CHECK_EQUAL(1, channel);

        ScanDecodeChanspec(42 | (7 << 11) | (1 << 14), SCAN_IO_TYPE_D11AC, &channel, &band, &bandwidth);
        CHECK_EQUAL(42, channel);
        CHECK_EQUAL(0, band);
        CHECK_EQUAL(0, bandwidth);
    }

    TEST(ChanspecTests, D11nUsesItsOwnFieldPositions)
    {
        ScanDecodeChanspec(1 | (3 << 8) | (2 << 10) | (2 << 12), SCAN_IO_TYPE_D11N, &channel, &band, &bandwidth);
        CHECK_EQUAL(1, channel);
        CHECK_EQUAL(WIFI_BAND_2G, band);
        CHECK_EQUAL(20, bandwidth);

        ScanDecodeChanspec(38 | (1 << 8) | (3 << 10) | (1 << 12), SCAN_IO_TYPE_D11N, &channel, &band, &bandwidth);
        CHECK_EQUAL(36, channel);
        CHECK_EQUAL(WIFI_BAND_5G, band);
        CHECK_EQUAL(40, bandwidth);

        ScanDecodeChanspec(38 | (2 << 8) | (3 << 10) | (1 << 12), SCAN_IO_TYPE_D11N, &channel, &band, &bandwidth);
        CHECK_EQUAL(40, channel);
    }

    TEST(ScanSecurityTests, NoElementsIsOpenOrWep)
    {
        CHECK_EQUAL(0, ScanSecurity(0, nullptr, 0));
        CHECK_EQUAL(WIFI_SECURITY_PRIVACY, ScanSecurity(0x0011, nullptr, 0));
        STRCMP_EQUAL("open", WiFiSecurityName(0));
        STRCMP_EQUAL("WEP", WiFiSecurityName(WIFI_SECURITY_PRIVACY));
    }

    TEST(ScanSecurityTests, RsnKeyManagementsNameTheProtocol)
    {
        uint8_t rsn[sizeof(RSN_PSK_CCMP)];

        memcpy(rsn, RSN_PSK_CCMP, sizeof(rsn));
        CHECK_EQUAL(WIFI_SECURITY_PRIVACY | WIFI_SECURITY_RSN | WIFI_SECURITY_PSK | WIFI_SECURITY_CCMP, ScanSecurity(0x0010, rsn, sizeof(rsn)));
        STRCMP_EQUAL("WPA2", WiFiSecurityName(ScanSecurity(0x0010, rsn, sizeof(rsn))));

        rsn[19] = 8;
        STRCMP_EQUAL("WPA3", WiFiSecurityName(ScanSecurity(0x0010, rsn, sizeof(rsn))));

        rsn[19] = 1;
        STRCMP_EQUAL("WPA2-EAP", WiFiSecurityName(ScanSecurity(0x0010, rsn, sizeof(rsn))));

        rsn[19] = 18;
        STRCMP_EQUAL("OWE", WiFiSecurityName(ScanSecurity(0x0010, rsn, sizeof(rsn))));

        rsn[19] = 6;
        STRCMP_EQUAL("WPA2", WiFiSecurityName(ScanSecurity(0x0010, rsn, sizeof(rsn))));

        const uint8_t transition[] = {48, 24, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 2, 0, 0x00, 0x0F, 0xAC, 2, 0x00, 0x0F, 0xAC, 8, 0, 0};
        STRCMP_EQUAL("WPA2/WPA3", WiFiSecurityName(ScanSecurity(0x0010, transition, sizeof(transition))));
    }

    TEST(ScanSecurityTests, WpaVendorElementAloneAndBesideRsn)
    {
        const uint8_t wpa[] = {221, 22, 0x00, 0x50, 0xF2, 1, 1, 0, 0x00, 0x50, 0xF2, 2, 1, 0, 0x00, 0x50, 0xF2, 2, 1, 0, 0x00, 0x50, 0xF2, 2};
        const uint32_t security = ScanSecurity(0x0010, wpa, sizeof(wpa));

        CHECK_EQUAL(WIFI_SECURITY_PRIVACY | WIFI_SECURITY_WPA | WIFI_SECURITY_PSK | WIFI_SECURITY_TKIP, security);
        STRCMP_EQUAL("WPA", WiFiSecurityName(security));

        uint8_t both[sizeof(wpa) + sizeof(RSN_PSK_CCMP)];

        memcpy(both, wpa, sizeof(wpa));
        memcpy(both + sizeof(wpa), RSN_PSK_CCMP, sizeof(RSN_PSK_CCMP));
        STRCMP_EQUAL("WPA/WPA2", WiFiSecurityName(ScanSecurity(0x0010, both, sizeof(both))));

        //  Mixed mode: CCMP pairwise, TKIP the group cipher, which a join must allow too.

        uint8_t mixed[sizeof(RSN_PSK_CCMP)];

        memcpy(mixed, RSN_PSK_CCMP, sizeof(mixed));
        mixed[7] = 2;
        CHECK_EQUAL(WIFI_SECURITY_RSN | WIFI_SECURITY_PSK | WIFI_SECURITY_CCMP | WIFI_SECURITY_TKIP, ScanSecurity(0, mixed, sizeof(mixed)));

        const uint8_t other_vendor[] = {221, 8, 0x00, 0x50, 0xF2, 2, 1, 0, 0, 0};
        CHECK_EQUAL(0, ScanSecurity(0, other_vendor, sizeof(other_vendor)));
    }

    TEST(ScanSecurityTests, ShortAndOverrunningElementsAreReadAsFarAsTheyGo)
    {
        const uint8_t bare_rsn[] = {48, 6, 1, 0, 0x00, 0x0F, 0xAC, 4};
        CHECK_EQUAL(WIFI_SECURITY_RSN | WIFI_SECURITY_CCMP, ScanSecurity(0, bare_rsn, sizeof(bare_rsn)));
        STRCMP_EQUAL("WPA2-other", WiFiSecurityName(WIFI_SECURITY_RSN));

        const uint8_t no_group[] = {48, 4, 1, 0, 0x00, 0x0F};
        CHECK_EQUAL(WIFI_SECURITY_RSN, ScanSecurity(0, no_group, sizeof(no_group)));

        //  A pairwise count of 5 with room for one suite, then nothing.

        const uint8_t cut_short[] = {48, 12, 1, 0, 0x00, 0x0F, 0xAC, 4, 5, 0, 0x00, 0x0F, 0xAC, 4};
        CHECK_EQUAL(WIFI_SECURITY_RSN | WIFI_SECURITY_CCMP, ScanSecurity(0, cut_short, sizeof(cut_short)));

        //  An element whose length runs past the end is ignored, and so is everything after it.

        uint8_t overrun[sizeof(RSN_PSK_CCMP) + 2];

        overrun[0] = 0;
        overrun[1] = 200;
        memcpy(overrun + 2, RSN_PSK_CCMP, sizeof(RSN_PSK_CCMP));
        CHECK_EQUAL(0, ScanSecurity(0, overrun, sizeof(overrun)));

        CHECK_EQUAL(0, ScanSecurity(0, RSN_PSK_CCMP, 1));
    }

    TEST(BssInfoTests, ParsesTheFixedFieldsAndTheElements)
    {
        Bss bss;

        bss.ssid = "home";
        bss.rssi = -48;
        bss.capability = 0x0411;
        bss.chanspec = 42 | (1 << 8) | (4 << 11) | (3 << 14);
        bss.elements = RSN_PSK_CCMP;
        bss.elements_length = sizeof(RSN_PSK_CCMP);

        const uint32_t length = MakeBss(record, bss);

        CHECK_EQUAL(SCAN_OK, ScanParseBss(record, length, SCAN_IO_TYPE_D11AC, &entry));
        CHECK_EQUAL(0x10, entry.bssid[0]);
        CHECK_EQUAL(1, entry.bssid[5]);
        CHECK_EQUAL(4, entry.ssid_length);
        CHECK_EQUAL(0, memcmp(entry.ssid, "home", 4));
        CHECK_EQUAL(-48, entry.rssi);
        CHECK_EQUAL(-92, entry.noise);
        CHECK_EQUAL(0x0411, entry.capability);
        CHECK_EQUAL(40, entry.channel);
        CHECK_EQUAL(WIFI_BAND_5G, entry.band);
        CHECK_EQUAL(80, entry.bandwidth_mhz);
        STRCMP_EQUAL("WPA2", WiFiSecurityName(entry.security));

        //  The firmware's control channel, when it gives one, wins.

        bss.control_channel = 44;
        MakeBss(record, bss);
        CHECK_EQUAL(SCAN_OK, ScanParseBss(record, length, SCAN_IO_TYPE_D11AC, &entry));
        CHECK_EQUAL(44, entry.channel);
    }

    TEST(BssInfoTests, ClampsTheSsidAndRefusesElementsOutsideTheRecord)
    {
        Bss bss;
        const uint32_t length = MakeBss(record, bss);

        record[18] = 200;
        CHECK_EQUAL(SCAN_OK, ScanParseBss(record, length, SCAN_IO_TYPE_D11AC, &entry));
        CHECK_EQUAL(WIFI_SSID_LENGTH, entry.ssid_length);

        CHECK_EQUAL(SCAN_MALFORMED, ScanParseBss(record, SCAN_BSS_INFO_SIZE - 1, SCAN_IO_TYPE_D11AC, &entry));

        Write16(record + 116, SCAN_BSS_INFO_SIZE + 1);
        CHECK_EQUAL(SCAN_MALFORMED, ScanParseBss(record, length, SCAN_IO_TYPE_D11AC, &entry));

        Write16(record + 116, 100);
        Write32(record + 120, 29);
        CHECK_EQUAL(SCAN_MALFORMED, ScanParseBss(record, length, SCAN_IO_TYPE_D11AC, &entry));
        Write32(record + 120, 28);
        CHECK_EQUAL(SCAN_OK, ScanParseBss(record, length, SCAN_IO_TYPE_D11AC, &entry));
        Write32(record + 120, 0xFFFFFFFFu);
        CHECK_EQUAL(SCAN_MALFORMED, ScanParseBss(record, length, SCAN_IO_TYPE_D11AC, &entry));
    }

    TEST(ScanTableTests, KeepsTheStrongerReportOfEachBssid)
    {
        WiFiScanEntry weak = Entry(1, -70, "first");
        WiFiScanEntry strong = Entry(1, -40, "second");

        ScanTableAdd(&table, &weak);
        ScanTableAdd(&table, &strong);
        ScanTableAdd(&table, &weak);

        CHECK_EQUAL(1, table.count);
        CHECK_EQUAL(3, table.results);
        CHECK_EQUAL(-40, table.entries[0].rssi);
        CHECK_EQUAL(0, memcmp(table.entries[0].ssid, "second", 6));

        WiFiScanEntry other = Entry(2, -90);

        ScanTableAdd(&table, &other);
        CHECK_EQUAL(2, table.count);
        CHECK_EQUAL(0, table.dropped);
    }

    TEST(ScanTableTests, AHiddenNetworkKeepsTheNameAProbeGaveIt)
    {
        WiFiScanEntry named = Entry(3, -60, "secret");
        WiFiScanEntry beacon = Entry(3, -50, "");

        ScanTableAdd(&table, &named);
        ScanTableAdd(&table, &beacon);

        CHECK_EQUAL(1, table.count);
        CHECK_EQUAL(-50, table.entries[0].rssi);
        CHECK_EQUAL(6, table.entries[0].ssid_length);
        CHECK_EQUAL(0, memcmp(table.entries[0].ssid, "secret", 6));

        ScanTableClear(&table);
        ScanTableAdd(&table, &beacon);
        named.rssi = -80;
        ScanTableAdd(&table, &named);
        CHECK_EQUAL(-50, table.entries[0].rssi);
        CHECK_EQUAL(6, table.entries[0].ssid_length);
    }

    TEST(ScanTableTests, AFullTableKeepsTheStrongest)
    {
        for (uint32_t i = 0; i < WIFI_MAX_SCAN_ENTRIES; i++)
        {
            WiFiScanEntry entry = Entry(static_cast<uint8_t>(i), static_cast<int16_t>(-30 - static_cast<int16_t>(i)));

            ScanTableAdd(&table, &entry);
        }

        CHECK_EQUAL(WIFI_MAX_SCAN_ENTRIES, table.count);
        CHECK_EQUAL(0, table.dropped);

        WiFiScanEntry weaker = Entry(200, -100);
        ScanTableAdd(&table, &weaker);
        CHECK_EQUAL(1, table.dropped);

        WiFiScanEntry stronger = Entry(201, -20);
        ScanTableAdd(&table, &stronger);
        CHECK_EQUAL(2, table.dropped);
        CHECK_EQUAL(WIFI_MAX_SCAN_ENTRIES, table.count);

        int16_t weakest = 0;
        bool found = false;

        for (uint32_t i = 0; i < table.count; i++)
        {
            weakest = (table.entries[i].rssi < weakest) ? table.entries[i].rssi : weakest;
            found = found || (table.entries[i].bssid[5] == 201);
            CHECK(table.entries[i].bssid[5] != 200);
        }

        CHECK_TRUE(found);
        CHECK_EQUAL(-92, weakest);
    }

    TEST(EscanResultsTests, AddsEveryRecordOfOurScan)
    {
        Bss records[3];

        records[0].last_bssid_byte = 1;
        records[1].last_bssid_byte = 2;
        records[1].elements = RSN_PSK_CCMP;
        records[1].elements_length = sizeof(RSN_PSK_CCMP);
        records[2].last_bssid_byte = 1;
        records[2].rssi = -30;

        const uint32_t length = MakeResults(results, 9, records, 3);

        CHECK_EQUAL(SCAN_OK, ScanAddResults(&table, results, length, 9, SCAN_IO_TYPE_D11AC));
        CHECK_EQUAL(2, table.count);
        CHECK_EQUAL(3, table.results);
        CHECK_EQUAL(-30, table.entries[0].rssi);
        CHECK_EQUAL(6, table.entries[1].channel);
    }

    TEST(EscanResultsTests, AnotherScansResultsAreIgnored)
    {
        Bss record;
        const uint32_t length = MakeResults(results, 9, &record, 1);

        CHECK_EQUAL(SCAN_OTHER_SCAN, ScanAddResults(&table, results, length, 10, SCAN_IO_TYPE_D11AC));
        CHECK_EQUAL(0, table.count);
        CHECK_EQUAL(0, table.dropped);
    }

    TEST(EscanResultsTests, MalformedRecordsStopTheWalkKeepingEarlierOnes)
    {
        Bss records[2];

        records[1].last_bssid_byte = 2;

        const uint32_t length = MakeResults(results, 4, records, 2);

        Write32(results + 12 + SCAN_BSS_INFO_SIZE + 4, SCAN_BSS_INFO_SIZE + 1);
        CHECK_EQUAL(SCAN_MALFORMED, ScanAddResults(&table, results, length, 4, SCAN_IO_TYPE_D11AC));
        CHECK_EQUAL(1, table.count);
        CHECK_EQUAL(1, table.dropped);

        Write32(results + 12 + SCAN_BSS_INFO_SIZE + 4, SCAN_BSS_INFO_SIZE - 1);
        CHECK_EQUAL(SCAN_MALFORMED, ScanAddResults(&table, results, length, 4, SCAN_IO_TYPE_D11AC));

        //  A count larger than the records there, and a buffer length larger than what arrived.

        MakeResults(results, 4, records, 2);
        Write16(results + 10, 3);
        CHECK_EQUAL(SCAN_MALFORMED, ScanAddResults(&table, results, length, 4, SCAN_IO_TYPE_D11AC));

        MakeResults(results, 4, records, 2);
        CHECK_EQUAL(SCAN_MALFORMED, ScanAddResults(&table, results, length - 1, 4, SCAN_IO_TYPE_D11AC));
        CHECK_EQUAL(SCAN_MALFORMED, ScanAddResults(&table, results, 11, 4, SCAN_IO_TYPE_D11AC));
    }

    TEST(EscanResultsTests, TheFinalEventsEmptyResultsAreFine)
    {
        const uint32_t length = MakeResults(results, 4, nullptr, 0);

        CHECK_EQUAL(12, length);
        CHECK_EQUAL(SCAN_OK, ScanAddResults(&table, results, length, 4, SCAN_IO_TYPE_D11AC));
        CHECK_EQUAL(0, table.count);
    }

    TEST(EscanResultsTests, RandomPayloadsStayInBounds)
    {
        Bss records[4];

        for (uint32_t i = 0; i < 4; i++)
        {
            records[i].last_bssid_byte = static_cast<uint8_t>(i);
            records[i].elements = RSN_PSK_CCMP;
            records[i].elements_length = sizeof(RSN_PSK_CCMP);
        }

        const uint32_t length = MakeResults(results, 4, records, 4);
        uint8_t mutated[sizeof(results)];

        for (uint32_t round = 0; round < 100000; round++)
        {
            memcpy(mutated, results, length);

            for (uint32_t flips = 1 + NextRandom() % 8; flips > 0; flips--)
            {
                mutated[NextRandom() % length] = static_cast<uint8_t>(NextRandom());
            }

            const uint32_t cut = (NextRandom() % 4 == 0) ? NextRandom() % (length + 1) : length;

            ScanAddResults(&table, mutated, cut, 4, (round % 2) ? SCAN_IO_TYPE_D11N : SCAN_IO_TYPE_D11AC);

            Event event;
            EventParse(mutated, cut, &event);

            CHECK(table.count <= WIFI_MAX_SCAN_ENTRIES);
        }

        for (uint32_t i = 0; i < table.count; i++)
        {
            CHECK(table.entries[i].ssid_length <= WIFI_SSID_LENGTH);
        }
    }

    TEST(KernelScanEntryTests, ImpossibleEntriesAreDroppedInOrder)
    {
        WiFiScanEntry entries[4] = {Entry(1, -10), Entry(2, -20), Entry(3, -30), Entry(4, -40)};

        entries[1].ssid_length = 33;
        entries[3].band = 3;

        CHECK_EQUAL(2, KeepValidScanEntries(entries, 4));
        CHECK_EQUAL(1, entries[0].bssid[5]);
        CHECK_EQUAL(3, entries[1].bssid[5]);
        CHECK_EQUAL(0, KeepValidScanEntries(entries, 0));
    }

    TEST(KernelScanEntryTests, SortsStrongestFirstKeepingTiesInOrder)
    {
        WiFiScanEntry entries[5] = {Entry(1, -70), Entry(2, -40), Entry(3, -70), Entry(4, -90), Entry(5, -40)};

        SortBySignal(entries, 5);

        const uint8_t order[5] = {2, 5, 1, 3, 4};

        for (uint32_t i = 0; i < 5; i++)
        {
            CHECK_EQUAL(order[i], entries[i].bssid[5]);
        }
    }

    TEST(KernelScanEntryTests, PrintableSsidReplacesWhatATerminalWouldAct)
    {
        WiFiScanEntry entry = Entry(1, -50, "ab");
        char text[WIFI_SSID_LENGTH + 1];

        entry.ssid[1] = '\x1b';
        entry.ssid_length = 3;
        entry.ssid[2] = static_cast<char>(0xC3);
        PrintableSsid(entry, text);
        STRCMP_EQUAL("a??", text);

        entry.ssid_length = 0;
        PrintableSsid(entry, text);
        STRCMP_EQUAL("", text);

        memset(entry.ssid, 'z', WIFI_SSID_LENGTH);
        entry.ssid_length = 200;
        PrintableSsid(entry, text);
        CHECK_EQUAL(WIFI_SSID_LENGTH, strnlen(text, 64));
    }
} // namespace
