// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Joining a network: the requests that start a join (layouts as OpenBSD's bwfmreg.h gives them: bwfm_ext_join_params,
//      bwfm_join_params, bwfm_wsec_pmk), and the link's state, driven by the firmware's events.  WPA2-PSK's handshake
//      is the firmware supplicant's, so a secure link is up only once the supplicant reports its keys.  Pure:
//      host-tested.
//
//      LinkJoin(&link, secure);                  //  after sending the join
//      LinkEvent(&link, &event);                 //  each event; then, if link.changed, post the link's state
//      LinkPoll(&link);                          //  each poll: a join that doesn't finish times out

#include <stdint.h>

#include "events.h"
#include "wifi.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define JOIN_PARAMS_SIZE                68      /* the "join" iovar: SSID 36, scan 20, association 12 */
#define JOIN_SSID_PARAMS_SIZE           48      /* SET_SSID, for firmware without the iovar: SSID 36, association 12 */
#define JOIN_PMK_SIZE                   70

#define JOIN_WSEC_TKIP                  0x02
#define JOIN_WSEC_AES                   0x04
#define JOIN_WPA_AUTH_WPA2_PSK          0x80

//  Not in OpenBSD or Plan 9, neither of which uses the firmware supplicant: PSK_SUP's status once the keys are set.

#define JOIN_SUPPLICANT_KEYED           6

#define LINK_JOIN_POLLS                 1000    /* ~20 s at the driver's 20 ms poll */

typedef struct Link
{
    uint32_t state;                     //  WIFI_LINK_*
    uint32_t cause;                     //  WIFI_CAUSE_*, when down
    uint32_t join;                      //  the number of the last join
    int secure;                         //  up only once the supplicant has keys
    int associated;                     //  SET_SSID succeeded
    int up;                             //  the last LINK event said up
    int keyed;
    int reached;                        //  an association succeeded, so a later failure is the handshake's
    int refused;                        //  an authentication or association failed
    uint32_t polls;                     //  since the join started
    uint32_t event;                     //  the event that decided the last change
    uint32_t event_status;
    uint32_t event_reason;
    uint32_t supplicant_status;         //  the last PSK_SUP's
    uint32_t supplicant_reason;
    uint8_t bssid[6];
    uint8_t departed[6];                //  the BSSID left for this join: its parting events aren't the join's
    int departing;                      //  until the join hears from its own network
    int changed;                        //  a change to post
    int abandon;                        //  a join failed: tell the firmware to stop trying
    uint32_t ups;
    uint32_t losses;
} Link;

//  'bssid' names the BSS to join, or is null for any BSS of the SSID, which the firmware picks.

uint32_t JoinWriteParams(uint8_t out[JOIN_PARAMS_SIZE], const char *ssid, uint32_t ssid_length, const uint8_t *bssid);

uint32_t JoinWriteSsidParams(uint8_t out[JOIN_SSID_PARAMS_SIZE], const char *ssid, uint32_t ssid_length, const uint8_t *bssid);

//  A passphrase of 8 to 63 printable characters, or the PSK as 64 hex digits; 0 for anything else.

uint32_t JoinWritePmk(uint8_t out[JOIN_PMK_SIZE], const char *passphrase, uint32_t length);

//  "wsec" for WPA2: AES, and TKIP too when the network offers it (as a group cipher, most often).

uint32_t JoinWsec(uint32_t ciphers);

//  Before joining while joined: the link goes down quietly, and the parting events of the BSSID it leaves are ignored
//      until the next join hears from its own network.

void LinkDepart(Link *link);

void LinkJoin(Link *link, int secure);

void LinkEvent(Link *link, const Event *event);

void LinkPoll(Link *link);

void LinkLeave(Link *link);

#ifdef __cplusplus
}
#endif
