// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/wifi_scan.h"

uint32_t KeepValidScanEntries(WiFiScanEntry *entries, uint32_t count)
{
    uint32_t kept = 0;

    for (uint32_t i = 0; i < count; i++)
    {
        if ((entries[i].ssid_length <= WIFI_SSID_LENGTH) && (entries[i].band <= WIFI_BAND_5G))
        {
            if (kept != i)
            {
                entries[kept] = entries[i];
            }

            kept++;
        }
    }

    return kept;
}

void SortBySignal(WiFiScanEntry *entries, uint32_t count)
{
    for (uint32_t i = 1; i < count; i++)
    {
        const WiFiScanEntry entry = entries[i];
        uint32_t at = i;

        while ((at > 0) && (entries[at - 1].rssi < entry.rssi))
        {
            entries[at] = entries[at - 1];
            at--;
        }

        entries[at] = entry;
    }
}

const char *WiFiSecurityName(uint32_t security)
{
    const bool rsn = (security & WIFI_SECURITY_RSN) != 0;
    const bool wpa = (security & WIFI_SECURITY_WPA) != 0;
    const bool psk = (security & WIFI_SECURITY_PSK) != 0;
    const bool sae = (security & WIFI_SECURITY_SAE) != 0;

    if (!rsn && !wpa)
    {
        return ((security & WIFI_SECURITY_PRIVACY) != 0) ? "WEP" : "open";
    }

    if ((security & WIFI_SECURITY_OWE) != 0)
    {
        return "OWE";
    }

    if (rsn && sae)
    {
        return psk ? "WPA2/WPA3" : "WPA3";
    }

    if (psk)
    {
        return (rsn && wpa) ? "WPA/WPA2" : rsn ? "WPA2" : "WPA";
    }

    if ((security & WIFI_SECURITY_EAP) != 0)
    {
        return rsn ? "WPA2-EAP" : "WPA-EAP";
    }

    return rsn ? "WPA2-other" : "WPA-other";
}

void PrintableSsid(const WiFiScanEntry &entry, char (&text)[WIFI_SSID_LENGTH + 1])
{
    PrintableSsid(entry.ssid, entry.ssid_length, text);
}

void PrintableSsid(const char *ssid, size_t length, char (&text)[WIFI_SSID_LENGTH + 1])
{
    length = (length <= WIFI_SSID_LENGTH) ? length : WIFI_SSID_LENGTH;

    for (size_t i = 0; i < length; i++)
    {
        const char c = ssid[i];

        text[i] = ((c >= ' ') && (c <= '~')) ? c : '?';
    }

    text[length] = '\0';
}
