// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "uapi/wifi.h"

//  What the kernel decides before a join: whether the network found is one the firmware supplicant can join, and with
//      which security; and the credentials in /wifi.txt.  Pure, host-tested.

typedef enum class WiFiJoinChoiceResult : uint32_t
{
    JOIN = 0,
    NOT_FOUND,
    NOT_ON_BAND,            //  found, but not on the band required
    NEEDS_PASSPHRASE,
    OPEN_NETWORK,           //  a passphrase was given for a network that has none
    WEP,
    WPA_ONLY,               //  WPA without WPA2
    WPA3_ONLY,              //  SAE: the firmware has no WPA3
    ENTERPRISE,
    OWE,
    OTHER,                  //  RSN with no key management the driver knows
} WiFiJoinChoiceResult;

struct WiFiJoinChoice
{
    WiFiJoinChoiceResult result;
    uint32_t security;      //  WIFI_JOIN_*
    uint32_t ciphers;       //  WIFI_SECURITY_CCMP and TKIP, for WPA2
    uint32_t entry;         //  the entry chosen from, when found
};

//  WPA2's: 8 to 63 printable ASCII characters, or the PSK as 64 hex digits.

bool ValidWiFiPassphrase(const char *passphrase, size_t length);

//  From the entries of a scan, strongest first: the first with the SSID decides.  WPA2/WPA3 transition networks are
//      joined with WPA2.  'band' (WIFI_BAND_*, 0 for any) narrows the entries: a required band to that band alone, a
//      preferred one to that band when the network answered on it.

WiFiJoinChoice ChooseWiFiJoin(const WiFiScanEntry *entries, uint32_t count, const char *ssid, size_t ssid_length, bool has_passphrase,
                              uint32_t band = 0, bool band_required = false);

//  "2.4" or "5", with or without "GHz" (any case, a space before it or not); "any" is 0.  False for anything else.

bool ParseWiFiBand(const char *text, size_t length, uint32_t &band);

//  Why a network can't be joined, as a phrase: "no network of that name answered a scan", ...

const char *ToString(WiFiJoinChoiceResult result);

//  WIFI_CAUSE_* as a phrase: "no network of that name answered", "the passphrase is wrong, most likely", ...

const char *WiFiLinkCauseName(uint32_t cause);

constexpr const char *WIFI_CONFIG_PATH = "/wifi.txt";
constexpr size_t WIFI_CONFIG_MAX_SIZE = 1024;

typedef enum class WiFiConfigResult : uint32_t
{
    SUCCESS = 0,
    NO_SSID,
    BAD_LINE,               //  not "key = value", or a key it doesn't know
    BAD_SSID,               //  empty or longer than 32 bytes
    BAD_PASSPHRASE,
    BAD_COUNTRY,            //  not two letters
    BAD_BAND,
} WiFiConfigResult;

struct WiFiConfig
{
    char ssid[WIFI_SSID_LENGTH];
    size_t ssid_length;
    char passphrase[WIFI_PASSPHRASE_LENGTH];
    size_t passphrase_length;           //  0 for an open network
    char country[WIFI_COUNTRY_LENGTH];  //  upper case, or empty for the firmware's default
    uint32_t band;                      //  the band preferred, WIFI_BAND_*; 0 for none
    uint32_t line;                      //  of the error
};

//  Lines of "key = value": ssid, passphrase, country and band; '#' starts a comment line.  Spaces around the key and
//      the value are dropped; a value in double quotes keeps them.
//
//      ssid = My Network
//      passphrase = "correct horse battery staple"
//      country = GB
//      band = 5

WiFiConfigResult ParseWiFiConfig(const char *text, size_t length, WiFiConfig &config);

const char *ToString(WiFiConfigResult result);
