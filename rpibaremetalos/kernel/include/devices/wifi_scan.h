// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "uapi/wifi.h"

//  What the kernel does with a scan's entries, which come from the air through the driver and are untrusted.

//  Drops entries whose SSID length or band is impossible, keeping the order of the rest; the count kept.

uint32_t KeepValidScanEntries(WiFiScanEntry *entries, uint32_t count);

//  Strongest first; entries of equal strength keep their order.

void SortBySignal(WiFiScanEntry *entries, uint32_t count);

//  "open", "WEP", "WPA2", "WPA2/WPA3", "WPA3", "WPA2-EAP" and so on.

const char *WiFiSecurityName(uint32_t security);

//  The SSID with each byte outside printable ASCII as '?'; empty for a hidden network.

void PrintableSsid(const WiFiScanEntry &entry, char (&text)[WIFI_SSID_LENGTH + 1]);

void PrintableSsid(const char *ssid, size_t length, char (&text)[WIFI_SSID_LENGTH + 1]);
