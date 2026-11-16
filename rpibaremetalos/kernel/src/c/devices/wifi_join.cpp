// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/wifi_join.h"

#include <string.h>

namespace
{
    constexpr size_t PSK_HEX_LENGTH = 64;

    bool Hex(char c)
    {
        return ((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'f')) || ((c >= 'A') && (c <= 'F'));
    }

    bool Space(char c)
    {
        return (c == ' ') || (c == '\t') || (c == '\r');
    }

    struct Span
    {
        const char *text;
        size_t length;

        bool Is(const char *word) const
        {
            const size_t word_length = strnlen(word, 32);

            return (length == word_length) && (strncmp(text, word, length) == 0);
        }
    };

    Span Trim(const char *text, size_t length)
    {
        while ((length > 0) && Space(*text))
        {
            text++;
            length--;
        }

        while ((length > 0) && Space(text[length - 1]))
        {
            length--;
        }

        return Span{text, length};
    }

    Span Unquote(Span value)
    {
        if ((value.length >= 2) && (value.text[0] == '"') && (value.text[value.length - 1] == '"'))
        {
            return Span{value.text + 1, value.length - 2};
        }

        return value;
    }

    WiFiConfigResult Apply(Span key, Span value, WiFiConfig &config)
    {
        if (key.Is("ssid"))
        {
            if ((value.length == 0) || (value.length > WIFI_SSID_LENGTH))
            {
                return WiFiConfigResult::BAD_SSID;
            }

            memcpy(config.ssid, value.text, value.length);
            config.ssid_length = value.length;
        }
        else if (key.Is("passphrase"))
        {
            if ((value.length != 0) && !ValidWiFiPassphrase(value.text, value.length))
            {
                return WiFiConfigResult::BAD_PASSPHRASE;
            }

            memcpy(config.passphrase, value.text, value.length);
            config.passphrase_length = value.length;
        }
        else if (key.Is("country"))
        {
            memset(config.country, 0, sizeof(config.country));

            if (value.length == 0)
            {
                return WiFiConfigResult::SUCCESS;
            }

            for (size_t i = 0; i < value.length; i++)
            {
                const char c = ((value.text[i] >= 'a') && (value.text[i] <= 'z')) ? static_cast<char>(value.text[i] - 'a' + 'A') : value.text[i];

                if ((value.length != 2) || (c < 'A') || (c > 'Z'))
                {
                    return WiFiConfigResult::BAD_COUNTRY;
                }

                config.country[i] = c;
            }
        }
        else if (key.Is("band"))
        {
            if (!ParseWiFiBand(value.text, value.length, config.band))
            {
                return WiFiConfigResult::BAD_BAND;
            }
        }
        else
        {
            return WiFiConfigResult::BAD_LINE;
        }

        return WiFiConfigResult::SUCCESS;
    }

    uint32_t FindSsid(const WiFiScanEntry *entries, uint32_t count, const char *ssid, size_t ssid_length, uint32_t band)
    {
        uint32_t at = 0;

        while ((at < count) && ((entries[at].ssid_length != ssid_length) || (memcmp(entries[at].ssid, ssid, ssid_length) != 0) ||
                                ((band != 0) && (entries[at].band != band))))
        {
            at++;
        }

        return at;
    }

    bool SameLetters(const char *text, size_t length, const char *word)
    {
        size_t i = 0;

        for (; (i < length) && (word[i] != '\0'); i++)
        {
            const char c = ((text[i] >= 'A') && (text[i] <= 'Z')) ? static_cast<char>(text[i] - 'A' + 'a') : text[i];

            if (c != word[i])
            {
                return false;
            }
        }

        return (i == length) && (word[i] == '\0');
    }
} // namespace

bool ParseWiFiBand(const char *text, size_t length, uint32_t &band)
{
    if (SameLetters(text, length, "any"))
    {
        band = 0;
        return true;
    }

    size_t number = ((length > 3) && SameLetters(text + length - 3, 3, "ghz")) ? length - 3 : length;

    while ((number < length) && (number > 0) && (text[number - 1] == ' '))
    {
        number--;
    }

    if (SameLetters(text, number, "2.4"))
    {
        band = WIFI_BAND_2G;
        return true;
    }

    if (SameLetters(text, number, "5"))
    {
        band = WIFI_BAND_5G;
        return true;
    }

    return false;
}

bool ValidWiFiPassphrase(const char *passphrase, size_t length)
{
    const bool psk = (length == PSK_HEX_LENGTH);

    if ((passphrase == nullptr) || (((length < 8) || (length > 63)) && !psk))
    {
        return false;
    }

    for (size_t i = 0; i < length; i++)
    {
        if (psk ? !Hex(passphrase[i]) : ((passphrase[i] < ' ') || (passphrase[i] > '~')))
        {
            return false;
        }
    }

    return true;
}

WiFiJoinChoice ChooseWiFiJoin(const WiFiScanEntry *entries, uint32_t count, const char *ssid, size_t ssid_length, bool has_passphrase,
                              uint32_t band, bool band_required)
{
    WiFiJoinChoice choice = {WiFiJoinChoiceResult::NOT_FOUND, WIFI_JOIN_OPEN, 0, 0};
    const uint32_t anywhere = FindSsid(entries, count, ssid, ssid_length, 0);
    uint32_t at = FindSsid(entries, count, ssid, ssid_length, band);

    if ((at == count) && !band_required)
    {
        at = anywhere;
    }

    if (at == count)
    {
        choice.result = (anywhere < count) ? WiFiJoinChoiceResult::NOT_ON_BAND : WiFiJoinChoiceResult::NOT_FOUND;
        return choice;
    }

    const uint32_t security = entries[at].security;
    const bool rsn = (security & WIFI_SECURITY_RSN) != 0;

    choice.entry = at;

    if (!rsn && ((security & WIFI_SECURITY_WPA) == 0))
    {
        choice.result = ((security & WIFI_SECURITY_PRIVACY) != 0) ? WiFiJoinChoiceResult::WEP
                        : has_passphrase                          ? WiFiJoinChoiceResult::OPEN_NETWORK
                                                                  : WiFiJoinChoiceResult::JOIN;
    }
    else if ((security & WIFI_SECURITY_OWE) != 0)
    {
        choice.result = WiFiJoinChoiceResult::OWE;
    }
    else if ((security & WIFI_SECURITY_PSK) != 0)
    {
        choice.result = !rsn ? WiFiJoinChoiceResult::WPA_ONLY : has_passphrase ? WiFiJoinChoiceResult::JOIN : WiFiJoinChoiceResult::NEEDS_PASSPHRASE;
        choice.security = WIFI_JOIN_WPA2_PSK;
        choice.ciphers = security & (WIFI_SECURITY_CCMP | WIFI_SECURITY_TKIP);
    }
    else if ((security & WIFI_SECURITY_SAE) != 0)
    {
        choice.result = WiFiJoinChoiceResult::WPA3_ONLY;
    }
    else if ((security & WIFI_SECURITY_EAP) != 0)
    {
        choice.result = WiFiJoinChoiceResult::ENTERPRISE;
    }
    else
    {
        choice.result = WiFiJoinChoiceResult::OTHER;
    }

    return choice;
}

const char *ToString(WiFiJoinChoiceResult result)
{
    switch (result)
    {
    case WiFiJoinChoiceResult::JOIN:
        return "joinable";
    case WiFiJoinChoiceResult::NOT_FOUND:
        return "no network of that name answered a scan";
    case WiFiJoinChoiceResult::NOT_ON_BAND:
        return "the network didn't answer a scan on that band";
    case WiFiJoinChoiceResult::NEEDS_PASSPHRASE:
        return "the network is WPA2 and needs a passphrase";
    case WiFiJoinChoiceResult::OPEN_NETWORK:
        return "the network is open: join it without a passphrase";
    case WiFiJoinChoiceResult::WEP:
        return "the network uses WEP, which the driver doesn't join";
    case WiFiJoinChoiceResult::WPA_ONLY:
        return "the network is WPA without WPA2, which the driver doesn't join";
    case WiFiJoinChoiceResult::WPA3_ONLY:
        return "the network is WPA3 only, which this firmware can't join";
    case WiFiJoinChoiceResult::ENTERPRISE:
        return "the network is enterprise (802.1X), which the driver doesn't join";
    case WiFiJoinChoiceResult::OWE:
        return "the network is enhanced open (OWE), which this firmware can't join";
    case WiFiJoinChoiceResult::OTHER:
        return "the network's key management is one the driver doesn't know";
    }

    return "unknown";
}

const char *WiFiLinkCauseName(uint32_t cause)
{
    switch (cause)
    {
    case WIFI_CAUSE_NONE:
        return "never joined";
    case WIFI_CAUSE_LEFT:
        return "left";
    case WIFI_CAUSE_NOT_FOUND:
        return "no network of that name answered";
    case WIFI_CAUSE_REFUSED:
        return "the access point refused the authentication or association";
    case WIFI_CAUSE_HANDSHAKE:
        return "the WPA2 handshake failed: the passphrase is wrong, most likely";
    case WIFI_CAUSE_TIMED_OUT:
        return "the join didn't finish in time";
    case WIFI_CAUSE_LOST:
        return "the access point or the firmware dropped the link";
    case WIFI_CAUSE_FAILED:
        return "the firmware failed the join";
    default:
        return "an unknown cause";
    }
}

WiFiConfigResult ParseWiFiConfig(const char *text, size_t length, WiFiConfig &config)
{
    memset(&config, 0, sizeof(config));

    size_t start = 0;

    for (uint32_t line = 1; start < length; line++)
    {
        size_t end = start;

        while ((end < length) && (text[end] != '\n'))
        {
            end++;
        }

        const Span content = Trim(text + start, end - start);

        start = end + 1;

        if ((content.length == 0) || (content.text[0] == '#'))
        {
            continue;
        }

        size_t equals = 0;

        while ((equals < content.length) && (content.text[equals] != '='))
        {
            equals++;
        }

        WiFiConfigResult result = WiFiConfigResult::BAD_LINE;

        if (equals < content.length)
        {
            result = Apply(Trim(content.text, equals), Unquote(Trim(content.text + equals + 1, content.length - equals - 1)), config);
        }

        if (result != WiFiConfigResult::SUCCESS)
        {
            config.line = line;
            return result;
        }
    }

    return (config.ssid_length != 0) ? WiFiConfigResult::SUCCESS : WiFiConfigResult::NO_SSID;
}

const char *ToString(WiFiConfigResult result)
{
    switch (result)
    {
    case WiFiConfigResult::SUCCESS:
        return "success";
    case WiFiConfigResult::NO_SSID:
        return "no ssid";
    case WiFiConfigResult::BAD_LINE:
        return "not \"key = value\" with a key of ssid, passphrase, country or band";
    case WiFiConfigResult::BAD_SSID:
        return "the ssid is empty or longer than 32 bytes";
    case WiFiConfigResult::BAD_PASSPHRASE:
        return "the passphrase is not 8-63 printable characters or 64 hex digits";
    case WiFiConfigResult::BAD_COUNTRY:
        return "the country is not two letters";
    case WiFiConfigResult::BAD_BAND:
        return "the band is not 2.4, 5 or any";
    }

    return "unknown";
}
