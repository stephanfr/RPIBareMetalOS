// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "join.h"

#define PMK_FLAG_PASSPHRASE             0x0001
#define PSK_HEX_LENGTH                  64

static void Fill(uint8_t *out, uint8_t value, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++)
    {
        out[i] = value;
    }
}

static void Store16(uint8_t *at, uint16_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
}

static void Store32(uint8_t *at, uint32_t value)
{
    Store16(at, (uint16_t)value);
    Store16(at + 2, (uint16_t)(value >> 16));
}

static uint32_t WriteSsid(uint8_t *out, const char *ssid, uint32_t ssid_length)
{
    const uint32_t length = (ssid_length < WIFI_SSID_LENGTH) ? ssid_length : WIFI_SSID_LENGTH;

    Fill(out, 0, 4 + WIFI_SSID_LENGTH);
    Store32(out, length);

    for (uint32_t i = 0; i < length; i++)
    {
        out[4 + i] = (uint8_t)ssid[i];
    }

    return 4 + WIFI_SSID_LENGTH;
}

//  The BSSID, or the broadcast address for any; then padding and no channels, so the firmware searches them all.

static uint32_t WriteAssociation(uint8_t *out, const uint8_t *bssid)
{
    for (uint32_t i = 0; i < 6; i++)
    {
        out[i] = (bssid != 0) ? bssid[i] : 0xFF;
    }

    Fill(out + 6, 0, 6);

    return 12;
}

//  The scan before the join with the firmware's own settings: -1 throughout, as OpenBSD and Plan 9 send it.

uint32_t JoinWriteParams(uint8_t out[JOIN_PARAMS_SIZE], const char *ssid, uint32_t ssid_length, const uint8_t *bssid)
{
    uint32_t at = WriteSsid(out, ssid, ssid_length);

    out[at] = 0xFF;
    Fill(out + at + 1, 0, 3);
    Fill(out + at + 4, 0xFF, 16);
    at += 20;

    return at + WriteAssociation(out + at, bssid);
}

uint32_t JoinWriteSsidParams(uint8_t out[JOIN_SSID_PARAMS_SIZE], const char *ssid, uint32_t ssid_length, const uint8_t *bssid)
{
    const uint32_t at = WriteSsid(out, ssid, ssid_length);

    return at + WriteAssociation(out + at, bssid);
}

static int Hex(char c)
{
    return ((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'f')) || ((c >= 'A') && (c <= 'F'));
}

uint32_t JoinWritePmk(uint8_t out[JOIN_PMK_SIZE], const char *passphrase, uint32_t length)
{
    const int psk = (length == PSK_HEX_LENGTH);

    if (((length < 8) || (length > 63)) && !psk)
    {
        return 0;
    }

    for (uint32_t i = 0; i < length; i++)
    {
        if (psk ? !Hex(passphrase[i]) : ((passphrase[i] < ' ') || (passphrase[i] > '~')))
        {
            return 0;
        }
    }

    Fill(out, 0, JOIN_PMK_SIZE);
    Store16(out, (uint16_t)length);
    Store16(out + 2, psk ? 0 : PMK_FLAG_PASSPHRASE);

    for (uint32_t i = 0; i < length; i++)
    {
        out[4 + i] = (uint8_t)passphrase[i];
    }

    return JOIN_PMK_SIZE;
}

uint32_t JoinWsec(uint32_t ciphers)
{
    return JOIN_WSEC_AES | (((ciphers & WIFI_SECURITY_TKIP) != 0) ? JOIN_WSEC_TKIP : 0);
}

static void Decided(Link *link, const Event *event)
{
    link->event = (event != 0) ? event->type : 0;
    link->event_status = (event != 0) ? event->status : 0;
    link->event_reason = (event != 0) ? event->reason : 0;
    link->changed = 1;
}

static void Reset(Link *link)
{
    link->associated = 0;
    link->up = 0;
    link->keyed = 0;
    link->reached = 0;
    link->refused = 0;
    link->polls = 0;
}

static void Fail(Link *link, uint32_t cause, const Event *event)
{
    link->state = WIFI_LINK_DOWN;
    link->cause = cause;
    link->abandon = 1;
    link->departing = 0;
    Reset(link);
    Decided(link, event);
}

//  Why a join failed, when the firmware doesn't say: past the association, a secure join failed in the handshake.

static uint32_t Classify(const Link *link)
{
    if (link->secure && (link->reached || link->associated))
    {
        return WIFI_CAUSE_HANDSHAKE;
    }

    return link->refused ? WIFI_CAUSE_REFUSED : WIFI_CAUSE_FAILED;
}

static void Lose(Link *link, const Event *event)
{
    link->state = WIFI_LINK_DOWN;
    link->cause = WIFI_CAUSE_LOST;
    link->losses++;
    Reset(link);
    Decided(link, event);
}

//  A join is up once associated with the link up and, if secure, keyed.  A link lost may come back without a join,
//      when the firmware reconnects by itself: then the link and the keys are enough.

static void Evaluate(Link *link, const Event *event)
{
    const int ready = link->up && (!link->secure || link->keyed);
    const int joined = (link->state == WIFI_LINK_JOINING) && link->associated && ready;
    const int recovered = (link->state == WIFI_LINK_DOWN) && (link->cause == WIFI_CAUSE_LOST) && ready;

    if (joined || recovered)
    {
        link->state = WIFI_LINK_UP;
        link->cause = WIFI_CAUSE_NONE;
        link->ups++;
        Decided(link, event);
    }
}

static void CopyAddress(Link *link, const Event *event)
{
    for (uint32_t i = 0; i < 6; i++)
    {
        link->bssid[i] = event->address[i];
    }
}

static int SameAddress(const uint8_t *a, const uint8_t *b)
{
    for (uint32_t i = 0; i < 6; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }

    return 1;
}

void LinkDepart(Link *link)
{
    if (link->state == WIFI_LINK_DOWN)
    {
        return;
    }

    static const uint8_t NONE[6] = {0, 0, 0, 0, 0, 0};

    for (uint32_t i = 0; i < 6; i++)
    {
        link->departed[i] = link->bssid[i];
    }

    link->departing = !SameAddress(link->departed, NONE);
    link->state = WIFI_LINK_DOWN;
    link->cause = WIFI_CAUSE_LEFT;
    Reset(link);
}

//  A parting event of the BSSID left: the disassociation's, arriving after the next join has started.

static int Parting(const Link *link, const Event *event)
{
    switch (event->type)
    {
    case EVENT_LINK:
        return ((event->flags & EVENT_FLAG_LINK_UP) == 0) && SameAddress(event->address, link->departed);
    case EVENT_DEAUTH:
    case EVENT_DEAUTH_IND:
    case EVENT_DISASSOC:
    case EVENT_DISASSOC_IND:
    case EVENT_PSK_SUP:
        return SameAddress(event->address, link->departed);
    default:
        return 0;
    }
}

void LinkJoin(Link *link, int secure)
{
    link->state = WIFI_LINK_JOINING;
    link->cause = WIFI_CAUSE_NONE;
    link->secure = secure;
    link->join++;
    link->abandon = 0;
    link->supplicant_status = 0;
    link->supplicant_reason = 0;
    Fill(link->bssid, 0, sizeof(link->bssid));
    Reset(link);
}

void LinkEvent(Link *link, const Event *event)
{
    const int joining = (link->state == WIFI_LINK_JOINING);
    const int was_up = (link->state == WIFI_LINK_UP);
    const int success = (event->status == EVENT_STATUS_SUCCESS);

    if ((link->state == WIFI_LINK_DOWN) && (link->cause != WIFI_CAUSE_LOST))
    {
        return;
    }

    if (joining && link->departing)
    {
        if (Parting(link, event))
        {
            return;
        }

        link->departing = 0;
    }

    switch (event->type)
    {
    case EVENT_SET_SSID:
        if (!joining)
        {
            break;
        }

        if (success)
        {
            link->associated = 1;
            CopyAddress(link, event);
        }
        else
        {
            Fail(link, (event->status == EVENT_STATUS_NO_NETWORKS) ? WIFI_CAUSE_NOT_FOUND : Classify(link), event);
            return;
        }
        break;

    case EVENT_AUTH:
        link->refused |= !success;
        break;

    case EVENT_ASSOC:
    case EVENT_REASSOC:
        link->reached |= success;
        link->refused |= !success;
        break;

    case EVENT_LINK:
        link->up = (event->flags & EVENT_FLAG_LINK_UP) != 0;

        if (link->up)
        {
            CopyAddress(link, event);
        }
        else if (joining)
        {
            Fail(link, Classify(link), event);
            return;
        }
        else if (was_up)
        {
            Lose(link, event);
            return;
        }
        break;

    case EVENT_DEAUTH:
    case EVENT_DEAUTH_IND:
    case EVENT_DISASSOC:
    case EVENT_DISASSOC_IND:
        if (joining)
        {
            Fail(link, Classify(link), event);
        }
        else if (was_up)
        {
            Lose(link, event);
        }
        return;

    case EVENT_PSK_SUP:
        if (!link->secure)
        {
            return;
        }

        link->supplicant_status = event->status;
        link->supplicant_reason = event->reason;

        if (event->status == JOIN_SUPPLICANT_KEYED)
        {
            link->keyed = 1;
        }
        else if (joining && (event->reason != 0))
        {
            Fail(link, WIFI_CAUSE_HANDSHAKE, event);
            return;
        }
        break;

    default:
        return;
    }

    Evaluate(link, event);
}

void LinkPoll(Link *link)
{
    if ((link->state == WIFI_LINK_JOINING) && (++link->polls >= LINK_JOIN_POLLS))
    {
        Fail(link, (link->secure && (link->reached || link->associated || link->up)) ? WIFI_CAUSE_HANDSHAKE : WIFI_CAUSE_TIMED_OUT, 0);
    }
}

void LinkLeave(Link *link)
{
    link->state = WIFI_LINK_DOWN;
    link->cause = WIFI_CAUSE_LEFT;
    link->abandon = 0;
    link->departing = 0;
    Reset(link);
    Decided(link, 0);
}
