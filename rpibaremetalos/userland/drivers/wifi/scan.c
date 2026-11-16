// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "scan.h"

#define ESCAN_VERSION                   1
#define ESCAN_ACTION_START              1
#define BSS_TYPE_ANY                    2
#define SCAN_TYPE_ACTIVE                0
#define SSID_RECORD_SIZE                36      /* a 32-bit length, then 32 bytes */

#define RESULTS_HEADER_SIZE             12      /* buflen, version, sync id, count */

#define BSS_BSSID                       8
#define BSS_CAPABILITY                  16
#define BSS_SSID_LENGTH                 18
#define BSS_SSID                        19
#define BSS_CHANSPEC                    72
#define BSS_RSSI                        78
#define BSS_NOISE                       80
#define BSS_CONTROL_CHANNEL             88
#define BSS_IE_OFFSET                   116
#define BSS_IE_LENGTH                   120

#define CAPABILITY_PRIVACY              0x0010

#define ELEMENT_RSN                     48
#define ELEMENT_VENDOR                  221

static void Copy(uint8_t *to, const uint8_t *from, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++)
    {
        to[i] = from[i];
    }
}

static void Fill(uint8_t *to, uint8_t value, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++)
    {
        to[i] = value;
    }
}

static uint16_t Little16(const uint8_t *at)
{
    return (uint16_t)(at[0] | ((uint32_t)at[1] << 8));
}

static uint32_t Little32(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

static uint8_t *Put16(uint8_t *at, uint16_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
    return at + 2;
}

static uint8_t *Put32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
    at[2] = (uint8_t)(value >> 16);
    at[3] = (uint8_t)(value >> 24);
    return at + 4;
}

static uint8_t *PutSsid(uint8_t *at, const char *ssid, uint32_t length)
{
    at = Put32(at, length);
    Fill(at, 0, WIFI_SSID_LENGTH);
    Copy(at, (const uint8_t *)ssid, length);
    return at + WIFI_SSID_LENGTH;
}

//  Plan 9's ether4330 lists a wildcard SSID first when it asks for one by name, so visible networks still answer.

uint32_t ScanWriteRequest(uint8_t *out, uint32_t capacity, uint16_t sync_id, const char *ssid, uint32_t ssid_length)
{
    const uint32_t ssids = (ssid_length > 0) ? 2 : 0;
    const uint32_t length = SCAN_REQUEST_SIZE + ssids * SSID_RECORD_SIZE;

    if ((ssid_length > WIFI_SSID_LENGTH) || (length > capacity))
    {
        return 0;
    }

    uint8_t *at = out;

    at = Put32(at, ESCAN_VERSION);
    at = Put16(at, ESCAN_ACTION_START);
    at = Put16(at, sync_id);
    at = PutSsid(at, ssid, 0);
    Fill(at, 0xFF, 6);
    at += 6;
    *at++ = BSS_TYPE_ANY;
    *at++ = SCAN_TYPE_ACTIVE;

    //  Probes, and the active, passive and home dwell times: the firmware's defaults.

    for (uint32_t i = 0; i < 4; i++)
    {
        at = Put32(at, 0xFFFFFFFFu);
    }

    //  No channel list, so every channel; the SSID count in the high half.

    at = Put32(at, ssids << 16);

    if (ssids > 0)
    {
        at = PutSsid(at, ssid, 0);
        at = PutSsid(at, ssid, ssid_length);
    }

    return (uint32_t)(at - out);
}

void ScanDecodeChanspec(uint16_t chanspec, uint32_t io_type, uint8_t *channel, uint8_t *band, uint8_t *bandwidth_mhz)
{
    const uint32_t center = chanspec & 0xFF;

    *channel = (uint8_t)center;
    *band = 0;
    *bandwidth_mhz = 0;

    if (io_type == SCAN_IO_TYPE_D11N)
    {
        const uint32_t sideband = (chanspec >> 8) & 0x3;
        const uint32_t bandwidth = (chanspec >> 10) & 0x3;
        const uint32_t which = (chanspec >> 12) & 0x3;

        *band = (which == 2) ? WIFI_BAND_2G : (which == 1) ? WIFI_BAND_5G : 0;
        *bandwidth_mhz = (bandwidth == 2) ? 20 : (bandwidth == 3) ? 40 : 0;

        if (bandwidth == 3)
        {
            *channel = (sideband == 1) ? (uint8_t)(center - 2) : (sideband == 2) ? (uint8_t)(center + 2) : (uint8_t)center;
        }

        return;
    }

    //  d11ac: the sideband counts 20 MHz channels up from the bottom of the block, four channel numbers apart.

    const uint32_t sideband = (chanspec >> 8) & 0x7;
    const uint32_t bandwidth = (chanspec >> 11) & 0x7;
    const uint32_t which = (chanspec >> 14) & 0x3;
    uint32_t below = 0;                 //  channel numbers from the center down to the lowest 20 MHz channel

    *band = (which == 0) ? WIFI_BAND_2G : (which == 3) ? WIFI_BAND_5G : 0;

    switch (bandwidth)
    {
    case 2:
        *bandwidth_mhz = 20;
        return;
    case 3:
        *bandwidth_mhz = 40;
        below = 2;
        break;
    case 4:
        *bandwidth_mhz = 80;
        below = 6;
        break;
    case 5:
        *bandwidth_mhz = 160;
        below = 14;
        break;
    default:
        return;
    }

    if ((sideband * 4 <= 2 * below) && (center >= below))
    {
        *channel = (uint8_t)(center - below + 4 * sideband);
    }
}

static uint32_t Cipher(const uint8_t *suite, const uint8_t oui[3])
{
    if ((suite[0] != oui[0]) || (suite[1] != oui[1]) || (suite[2] != oui[2]))
    {
        return 0;
    }

    return (suite[3] == 4) ? WIFI_SECURITY_CCMP : (suite[3] == 2) ? WIFI_SECURITY_TKIP : 0;
}

//  The suite lists of an RSN element, or of WPA's vendor element after its OUI and type: a version, a group cipher, then
//      counted lists of pairwise ciphers and of key managements.  'oui' is the suites' own: 00-0F-AC or 00-50-F2.
//      Lists cut short are read as far as they go.  The group cipher counts as offered: a join must allow it.

static uint32_t Suites(const uint8_t *at, uint32_t length, const uint8_t oui[3], int rsn)
{
    if (length < 6)
    {
        return 0;
    }

    uint32_t security = Cipher(at + 2, oui);

    at += 6;                            //  the version and the group cipher
    length -= 6;

    for (uint32_t list = 0; (list < 2) && (length >= 2); list++)
    {
        const uint32_t count = Little16(at);

        at += 2;
        length -= 2;

        for (uint32_t i = 0; (i < count) && (length >= 4); i++, at += 4, length -= 4)
        {
            if ((at[0] != oui[0]) || (at[1] != oui[1]) || (at[2] != oui[2]))
            {
                continue;
            }

            const uint8_t type = at[3];

            if (list == 0)
            {
                security |= Cipher(at, oui);
            }
            else if ((type == 2) || (rsn && ((type == 4) || (type == 6))))
            {
                security |= WIFI_SECURITY_PSK;
            }
            else if ((type == 1) || (rsn && ((type == 3) || (type == 5))))
            {
                security |= WIFI_SECURITY_EAP;
            }
            else if (rsn && ((type == 8) || (type == 9)))
            {
                security |= WIFI_SECURITY_SAE;
            }
            else if (rsn && (type == 18))
            {
                security |= WIFI_SECURITY_OWE;
            }
        }
    }

    return security;
}

uint32_t ScanSecurity(uint16_t capability, const uint8_t *elements, uint32_t length)
{
    static const uint8_t RSN_OUI[3] = {0x00, 0x0F, 0xAC};
    static const uint8_t WPA_OUI[3] = {0x00, 0x50, 0xF2};
    uint32_t security = ((capability & CAPABILITY_PRIVACY) != 0) ? WIFI_SECURITY_PRIVACY : 0;

    for (uint32_t at = 0; length - at >= 2;)
    {
        const uint8_t id = elements[at];
        const uint32_t size = elements[at + 1];
        const uint8_t *body = elements + at + 2;

        if (size > length - at - 2)
        {
            break;
        }

        if (id == ELEMENT_RSN)
        {
            security |= WIFI_SECURITY_RSN | Suites(body, size, RSN_OUI, 1);
        }
        else if ((id == ELEMENT_VENDOR) && (size >= 4) && (body[0] == WPA_OUI[0]) && (body[1] == WPA_OUI[1]) &&
                 (body[2] == WPA_OUI[2]) && (body[3] == 1))
        {
            security |= WIFI_SECURITY_WPA | Suites(body + 4, size - 4, WPA_OUI, 0);
        }

        at += 2 + size;
    }

    return security;
}

int ScanParseBss(const uint8_t *bss, uint32_t length, uint32_t io_type, WiFiScanEntry *entry)
{
    if (length < SCAN_BSS_INFO_SIZE)
    {
        return SCAN_MALFORMED;
    }

    const uint32_t ie_offset = Little16(bss + BSS_IE_OFFSET);
    const uint32_t ie_length = Little32(bss + BSS_IE_LENGTH);

    if ((ie_offset > length) || (ie_length > length - ie_offset))
    {
        return SCAN_MALFORMED;
    }

    Fill((uint8_t *)entry, 0, sizeof(*entry));
    Copy(entry->bssid, bss + BSS_BSSID, sizeof(entry->bssid));

    entry->ssid_length = (bss[BSS_SSID_LENGTH] <= WIFI_SSID_LENGTH) ? bss[BSS_SSID_LENGTH] : WIFI_SSID_LENGTH;
    Copy((uint8_t *)entry->ssid, bss + BSS_SSID, entry->ssid_length);

    entry->capability = Little16(bss + BSS_CAPABILITY);
    entry->rssi = (int16_t)Little16(bss + BSS_RSSI);
    entry->noise = (int8_t)bss[BSS_NOISE];

    ScanDecodeChanspec(Little16(bss + BSS_CHANSPEC), io_type, &entry->channel, &entry->band, &entry->bandwidth_mhz);

    //  The firmware fills in the control channel for 802.11n and later networks; for older ones the chanspec has it.

    if (bss[BSS_CONTROL_CHANNEL] != 0)
    {
        entry->channel = bss[BSS_CONTROL_CHANNEL];
    }

    entry->security = ScanSecurity(entry->capability, bss + ie_offset, ie_length);

    return SCAN_OK;
}

void ScanTableClear(ScanTable *table)
{
    table->count = 0;
    table->results = 0;
    table->dropped = 0;
}

void ScanTableAdd(ScanTable *table, const WiFiScanEntry *entry)
{
    uint32_t weakest = 0;

    table->results++;

    for (uint32_t i = 0; i < table->count; i++)
    {
        WiFiScanEntry *kept = &table->entries[i];

        if ((kept->bssid[0] == entry->bssid[0]) && (kept->bssid[1] == entry->bssid[1]) && (kept->bssid[2] == entry->bssid[2]) &&
            (kept->bssid[3] == entry->bssid[3]) && (kept->bssid[4] == entry->bssid[4]) && (kept->bssid[5] == entry->bssid[5]))
        {
            //  A probe response names a hidden network that its beacons leave out: keep the name from either report.

            const WiFiScanEntry *named = (entry->ssid_length > 0) ? entry : kept;
            const uint8_t ssid_length = named->ssid_length;
            char ssid[WIFI_SSID_LENGTH];

            Copy((uint8_t *)ssid, (const uint8_t *)named->ssid, WIFI_SSID_LENGTH);

            if (entry->rssi > kept->rssi)
            {
                *kept = *entry;
            }

            if (kept->ssid_length == 0)
            {
                kept->ssid_length = ssid_length;
                Copy((uint8_t *)kept->ssid, (const uint8_t *)ssid, WIFI_SSID_LENGTH);
            }

            return;
        }

        if (kept->rssi < table->entries[weakest].rssi)
        {
            weakest = i;
        }
    }

    if (table->count < WIFI_MAX_SCAN_ENTRIES)
    {
        table->entries[table->count++] = *entry;
        return;
    }

    table->dropped++;

    if (entry->rssi > table->entries[weakest].rssi)
    {
        table->entries[weakest] = *entry;
    }
}

int ScanAddResults(ScanTable *table, const uint8_t *data, uint32_t length, uint16_t sync_id, uint32_t io_type)
{
    if (length < RESULTS_HEADER_SIZE)
    {
        table->dropped++;
        return SCAN_MALFORMED;
    }

    const uint32_t buffer_length = Little32(data);
    const uint32_t count = Little16(data + 10);

    if (Little16(data + 8) != sync_id)
    {
        return SCAN_OTHER_SCAN;
    }

    if ((buffer_length < RESULTS_HEADER_SIZE) || (buffer_length > length))
    {
        table->dropped++;
        return SCAN_MALFORMED;
    }

    const uint8_t *at = data + RESULTS_HEADER_SIZE;
    uint32_t remaining = buffer_length - RESULTS_HEADER_SIZE;

    for (uint32_t i = 0; i < count; i++)
    {
        WiFiScanEntry entry;

        if (remaining < SCAN_BSS_INFO_SIZE)
        {
            table->dropped++;
            return SCAN_MALFORMED;
        }

        const uint32_t bss_length = Little32(at + 4);

        if ((bss_length < SCAN_BSS_INFO_SIZE) || (bss_length > remaining) || (ScanParseBss(at, bss_length, io_type, &entry) != SCAN_OK))
        {
            table->dropped++;
            return SCAN_MALFORMED;
        }

        ScanTableAdd(table, &entry);

        at += bss_length;
        remaining -= bss_length;
    }

    return SCAN_OK;
}
