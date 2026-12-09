// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The wifi channel: the kernel's calls to the WiFi driver (userland/drivers/wifi/).  Part of the user ABI
//      (include/uapi): plain C, also included by the kernel.  Its data area has the packet ring layout
//      (packet_ring.h): while the link is up the rings carry its Ethernet frames.  The driver posts the ring's status
//      (PACKET_RING_POST_STATUS) once the firmware runs, with its MAC, and whenever the link goes up or down, before
//      the WIFI_POST_LINK that says why.
//
//  The driver serves the channel once the chip answers on its backplane, so a served channel is a chip that works.
//      It then posts WIFI_POST_CHIP_READY, and the kernel loads the firmware: the image in chunks, each a
//      WIFI_REQUEST_LOAD with the chunk as call data, then the NVRAM and the CLM blob the same way, then
//      WIFI_REQUEST_START.  Every driver started posts it again, so a restarted driver gets the firmware again.
//
//      LOAD(FIRMWARE, 0, total) ... LOAD(FIRMWARE, n, total)  LOAD(NVRAM, 0, size)  LOAD(CLM, 0, total) ...  START
//
//  A scan returns as soon as the firmware has started it.  The driver posts WIFI_POST_SCAN_DONE when the firmware
//      says it has finished, or gives up on it, and SCAN_RESULTS then returns what it found, one entry per BSSID.
//
//      SCAN(ssid?)  ...  post SCAN_DONE  ...  SCAN_RESULTS
//
//  A join, too, returns once the firmware has it, with the join's number.  The driver posts WIFI_POST_LINK with that
//      number when the link comes up or the join fails, and again whenever the link goes down or comes back.  The
//      firmware's supplicant does WPA2-PSK's handshake.  A link the AP drops stays down until the kernel joins again.
//
//      JOIN(ssid, passphrase)  ...  post LINK(join, UP or DOWN with a cause)  ...  LEAVE
//
//  Everything in a reply comes from the chip, through the driver: the kernel treats it as untrusted.
//
//  The driver's argument is SD_CARD_ARGUMENT(controller, base clock) for the chip's SDIO controller (sd_card.h).

#include <stdint.h>

#include "channels.h"
#include "packet_ring.h"
#include "sd_card.h"

#define CHANNEL_NAME_WIFI               "wifi"

#define WIFI_REQUEST_STATUS             1       /* a WiFiStatusReply */
#define WIFI_REQUEST_LOAD               2       /* a WiFiLoadRequest with its chunk as data; a WiFiResultReply */
#define WIFI_REQUEST_START              3       /* a WiFiStartRequest; a WiFiResultReply */
#define WIFI_REQUEST_SCAN               4       /* a WiFiScanRequest; a WiFiResultReply once the scan has started,
                                                   its 'detail' the scan's number, which SCAN_DONE posts */
#define WIFI_REQUEST_SCAN_RESULTS       5       /* a WiFiScanResultsReply, its entries (WiFiScanEntry) as data */
#define WIFI_REQUEST_JOIN               6       /* a WiFiJoinRequest; a WiFiResultReply once the firmware has the join,
                                                   its 'detail' the join's number, which LINK posts */
#define WIFI_REQUEST_LEAVE              7       /* a WiFiResultReply */

#define WIFI_FILE_FIRMWARE              1       /* chunks in order, written into the chip's RAM as they arrive */
#define WIFI_FILE_NVRAM                 2       /* one chunk */
#define WIFI_FILE_CLM                   3       /* chunks in order, kept by the driver until START */

#define WIFI_MAX_CHUNK                  0x10000
#define WIFI_MAX_FIRMWARE               0xC0000
#define WIFI_MAX_NVRAM                  0x4000
#define WIFI_MAX_CLM                    0x10000

#define WIFI_POST_CHIP_READY            16      /* a WiFiReadyPost: the chip answered and waits for its firmware */
#define WIFI_POST_SCAN_DONE             17      /* a WiFiScanDonePost */
#define WIFI_POST_LINK                  18      /* a WiFiLinkPost */

#define WIFI_SUCCESS                    0
#define WIFI_BAD_REQUEST                -1
#define WIFI_OUT_OF_ORDER               -2      /* a chunk that doesn't follow the last, or START before every file */
#define WIFI_TOO_LARGE                  -3
#define WIFI_BUS_FAILED                 -4      /* an SDIO transfer to the chip failed */
#define WIFI_VERIFY_FAILED              -5      /* RAM read back differently; 'detail' is the offset */
#define WIFI_FIRMWARE_DID_NOT_START     -6      /* no HT clock, or function 2 never ready */
#define WIFI_CONTROL_FAILED             -7      /* the firmware didn't answer, or refused; 'detail' names the step */
#define WIFI_NOT_RUNNING                -8      /* the firmware isn't running */
#define WIFI_BUSY                       -9      /* a scan or a join is running */
#define WIFI_UNSUPPORTED                -10     /* the firmware's scan interface is one the driver doesn't speak */

//  The step of START that WIFI_CONTROL_FAILED's 'detail' names.

#define WIFI_STEP_CLM                   1
#define WIFI_STEP_MAC                   2
#define WIFI_STEP_COUNTRY               3
#define WIFI_STEP_POWER_SAVE            4       /* "mpc" off, then power management off */
#define WIFI_STEP_VERSION               5
#define WIFI_STEP_CAPABILITIES          6
#define WIFI_STEP_READ_MAC              7
#define WIFI_STEP_EVENTS                8       /* the event mask */
#define WIFI_STEP_SCAN_SETTINGS         9       /* scan dwell times, active scanning */
#define WIFI_STEP_UP                    10
#define WIFI_STEP_IO_TYPE               11
#define WIFI_STEP_JOIN_SECURITY         12      /* infra, auth, wsec, wpa_auth, sup_wpa */
#define WIFI_STEP_JOIN_KEY              13      /* the passphrase, through SET_WSEC_PMK */
#define WIFI_STEP_JOIN                  14
#define WIFI_STEP_LEAVE                 15

//  WiFiStatusReply.firmware_state

#define WIFI_FIRMWARE_NONE              0
#define WIFI_FIRMWARE_LOADING           1
#define WIFI_FIRMWARE_RUNNING           2
#define WIFI_FIRMWARE_FAILED            3

#define WIFI_MAX_CORES                  16
#define WIFI_VERSION_LENGTH             128

//  Why the driver dropped a frame from the chip as bad.

#define WIFI_BAD_HEADER                 0       /* its SDPCM header didn't parse */
#define WIFI_BAD_OFFSET                 1       /* its data offset lies outside it */
#define WIFI_BAD_DATA_HEADER            2       /* an event or data frame too short for its BCDC header */
#define WIFI_BAD_CHANNEL                3
#define WIFI_BAD_LENGTH                 4
#define WIFI_BAD_SUPERFRAME             5
#define WIFI_BAD_REASONS                6

#define WIFI_BAD_FRAME_KEPT             64
#define WIFI_CAPABILITIES_LENGTH        512
#define WIFI_COUNTRY_LENGTH             4       /* "GB" and its NUL, padded */
#define WIFI_SSID_LENGTH                32
#define WIFI_MAX_SCAN_ENTRIES           64      /* the strongest are kept */
#define WIFI_PASSPHRASE_LENGTH          64      /* WPA2: 8 to 63 characters, or the PSK as 64 hex digits */

//  WiFiScanEntry.band

#define WIFI_BAND_2G                    1
#define WIFI_BAND_5G                    2

//  WiFiScanEntry.security: what the beacon advertises.  PRIVACY alone is WEP.

#define WIFI_SECURITY_PRIVACY           0x0001  /* the capability's privacy bit */
#define WIFI_SECURITY_WPA               0x0002  /* the WPA vendor element */
#define WIFI_SECURITY_RSN               0x0004  /* the RSN element: WPA2 or WPA3 */
#define WIFI_SECURITY_PSK               0x0010
#define WIFI_SECURITY_SAE               0x0020
#define WIFI_SECURITY_EAP               0x0040  /* 802.1X: enterprise */
#define WIFI_SECURITY_OWE               0x0080
#define WIFI_SECURITY_CCMP              0x0100  /* a cipher offered, pairwise or group */
#define WIFI_SECURITY_TKIP              0x0200

//  WiFiScanResultsReply.outcome

#define WIFI_SCAN_NONE                  0       /* no scan since the firmware started */
#define WIFI_SCAN_RUNNING               1
#define WIFI_SCAN_COMPLETE              2
#define WIFI_SCAN_FAILED                3       /* the firmware ended it with 'firmware_status' */
#define WIFI_SCAN_TIMED_OUT             4       /* the driver gave up waiting for the firmware */

//  WiFiJoinRequest.security

#define WIFI_JOIN_OPEN                  0
#define WIFI_JOIN_WPA2_PSK              1

//  WiFiLinkPost.state

#define WIFI_LINK_DOWN                  0
#define WIFI_LINK_JOINING               1
#define WIFI_LINK_UP                    2

//  WiFiLinkPost.cause: why the link is down.

#define WIFI_CAUSE_NONE                 0       /* never joined */
#define WIFI_CAUSE_LEFT                 1
#define WIFI_CAUSE_NOT_FOUND            2       /* no network of that name answered */
#define WIFI_CAUSE_REFUSED              3       /* the AP refused the authentication or association */
#define WIFI_CAUSE_HANDSHAKE            4       /* associated, but WPA2's handshake failed: a wrong passphrase, most often */
#define WIFI_CAUSE_TIMED_OUT            5       /* the join didn't finish in time */
#define WIFI_CAUSE_LOST                 6       /* the link was up, and the AP or the firmware dropped it */
#define WIFI_CAUSE_FAILED               7       /* the firmware failed the join for another reason */
#define WIFI_CAUSE_LAST                 WIFI_CAUSE_FAILED

typedef struct WiFiRequest
{
    uint32_t kind;
} WiFiRequest;

typedef struct WiFiLoadRequest
{
    uint32_t kind;                              //  WIFI_REQUEST_LOAD
    uint32_t file;                              //  WIFI_FILE_*
    uint32_t offset;                            //  of this chunk in the file
    uint32_t total;                             //  the file's size
} WiFiLoadRequest;

typedef struct WiFiStartRequest
{
    uint32_t kind;                              //  WIFI_REQUEST_START
    uint32_t mac_valid;                         //  set the chip's MAC to 'mac'; else keep the chip's own
    uint8_t mac[PACKET_RING_MAC_LENGTH];
    char country[WIFI_COUNTRY_LENGTH];          //  ISO 3166 alpha-2, or empty for the firmware's default
    uint8_t reserved[2];
} WiFiStartRequest;

typedef struct WiFiResultReply
{
    int32_t result;                             //  WIFI_SUCCESS or an error
    uint32_t detail;
} WiFiResultReply;

typedef struct WiFiScanRequest
{
    uint32_t kind;                              //  WIFI_REQUEST_SCAN
    uint32_t ssid_length;                       //  0 for every network; else also probes for this one, if hidden
    char ssid[WIFI_SSID_LENGTH];
} WiFiScanRequest;

typedef struct WiFiScanEntry
{
    uint8_t bssid[PACKET_RING_MAC_LENGTH];
    uint8_t ssid_length;                        //  0 for a hidden network
    uint8_t channel;                            //  the control channel
    char ssid[WIFI_SSID_LENGTH];                //  'ssid_length' bytes, not NUL-terminated, any byte values
    int16_t rssi;                               //  dBm
    uint8_t band;                               //  WIFI_BAND_*, 0 if unknown
    uint8_t bandwidth_mhz;                      //  20, 40, 80 or 160; 0 if unknown
    uint32_t security;                          //  WIFI_SECURITY_*
    uint16_t capability;                        //  the beacon's capability field
    int8_t noise;                               //  dBm, 0 if unknown
    uint8_t reserved;
} WiFiScanEntry;

typedef struct WiFiScanResultsReply
{
    int32_t result;                             //  WIFI_SUCCESS, or WIFI_NOT_RUNNING
    uint32_t outcome;                           //  WIFI_SCAN_*, of the last scan
    int32_t firmware_status;                    //  the firmware's last escan status
    uint32_t scans;                             //  started since the firmware started
    uint32_t count;                             //  entries in the data
    uint32_t results;                           //  BSS reports the firmware sent, duplicates included
    uint32_t dropped;                           //  malformed, or lost to a full table
} WiFiScanResultsReply;

typedef struct WiFiScanDonePost
{
    uint32_t kind;                              //  WIFI_POST_SCAN_DONE
    uint32_t scan;                              //  WiFiScanResultsReply.scans when it started
    uint32_t outcome;
    uint32_t count;
} WiFiScanDonePost;

typedef struct WiFiJoinRequest
{
    uint32_t kind;                              //  WIFI_REQUEST_JOIN
    uint32_t security;                          //  WIFI_JOIN_*
    uint32_t ciphers;                           //  WPA2: WIFI_SECURITY_CCMP and TKIP as the network offers them
    uint32_t ssid_length;
    char ssid[WIFI_SSID_LENGTH];
    uint32_t passphrase_length;                 //  WPA2: 8-63, or 64 for the PSK in hex; never logged
    char passphrase[WIFI_PASSPHRASE_LENGTH];
    uint8_t bssid[PACKET_RING_MAC_LENGTH];      //  the BSS to join; all zero for whichever the firmware picks
    uint8_t reserved[2];
} WiFiJoinRequest;

//  The firmware event that decided a change, with its status and reason (an 802.11 reason code for a deauth or a
//      disassociation), for diagnosis.

typedef struct WiFiLinkPost
{
    uint32_t kind;                              //  WIFI_POST_LINK
    uint32_t join;                              //  the join's number
    uint32_t state;                             //  WIFI_LINK_UP or DOWN
    uint32_t cause;                             //  WIFI_CAUSE_*, when down
    uint32_t event;
    uint32_t event_status;
    uint32_t event_reason;
    uint8_t bssid[PACKET_RING_MAC_LENGTH];      //  the AP's, when up
    uint8_t reserved[2];
} WiFiLinkPost;

typedef struct WiFiReadyPost
{
    uint32_t kind;                              //  WIFI_POST_CHIP_READY
    uint32_t chip_id;
    uint32_t ram_size;
} WiFiReadyPost;

//  A core on the chip's backplane, from its enumeration ROM.  The ids are Broadcom's: 0x800 chipcommon, 0x812 the
//      802.11 MAC, 0x829 the SDIO device, 0x83E the ARM Cortex-R4, among others.

typedef struct WiFiCore
{
    uint32_t id;
    uint32_t revision;
    uint32_t base;
    uint32_t wrapper;
} WiFiCore;

typedef struct WiFiStatusReply
{
    int32_t result;
    uint32_t chip_id;                           //  0x4345 for the CYW43455
    uint32_t chip_revision;
    uint32_t bus_clock_hz;
    uint32_t bus_width;                         //  data lines: 1 or 4
    uint32_t core_count;                        //  at most WIFI_MAX_CORES
    WiFiCore cores[WIFI_MAX_CORES];
    uint32_t ram_base;
    uint32_t ram_size;
    uint32_t firmware_state;                    //  WIFI_FIRMWARE_*
    int32_t firmware_error;                     //  the WIFI_* error that failed it
    uint32_t firmware_detail;
    uint32_t save_restore;                      //  the chip keeps state across sleep
    uint8_t mac[PACKET_RING_MAC_LENGTH];        //  the firmware's, once running
    char country[WIFI_COUNTRY_LENGTH];
    uint8_t reserved[2];
    uint32_t frames_sent;                       //  on function 2, since the firmware started
    uint32_t frames_received;
    uint32_t events;
    uint32_t bad_frames;
    uint32_t credit_frames;                     //  of frames_received, a header alone: send credit and nothing else
    int32_t supplicant;                         //  1: the firmware answers sup_wpa (WPA2 in the chip); 0: not asked;
                                                //      negative: the firmware's error for it (-23: unsupported)
    uint32_t io_type;                           //  the chanspec encoding: 1 802.11n, 2 802.11ac
    uint32_t scan_version;                      //  the firmware's "scan_ver", 0 when it has none: the driver scans only with 0
    uint32_t scans;
    uint32_t malformed_events;
    uint32_t link_state;                        //  WIFI_LINK_*
    uint32_t link_cause;                        //  WIFI_CAUSE_*, when down
    uint32_t joins;
    uint32_t link_ups;
    uint32_t link_losses;
    uint32_t ssid_length;                       //  of the last join
    char ssid[WIFI_SSID_LENGTH];
    uint8_t bssid[PACKET_RING_MAC_LENGTH];      //  when up
    uint8_t channel;                            //  when up, 0 if unknown
    uint8_t band;                               //  WIFI_BAND_*, when up
    int32_t rssi;                               //  dBm, when up
    uint32_t supplicant_status;                 //  the last PSK_SUP event's status and reason, for diagnosis
    uint32_t supplicant_reason;
    uint32_t data_sent;                         //  Ethernet frames, since the driver started
    uint32_t data_received;                     //  into the receive ring
    uint32_t receive_drops;                     //  the ring full, the link down, or a length outside 14-1514
    uint32_t transmit_drops;                    //  the kernel's frames: the link down, or the bus failed
    uint32_t card_interrupt;                    //  1 when the chip's interrupt wakes the driver, 0 when it polls
    uint32_t card_interrupts;                   //  wakes the chip's interrupt caused
    uint32_t missed_interrupts;                 //  polls that found the chip raising something no interrupt woke for
    uint32_t other_wakes;                       //  kernel signals that came with the controller's card bit clear
    uint32_t miss_host_state;                   //  at the last miss, before the poll: SDHCI present state (DAT1 bit 21)
    uint32_t miss_host_flags;                   //      its interrupt status, status enable and signal enable
    uint32_t miss_host_mask;
    uint32_t miss_host_enable;
    uint32_t miss_card_interrupts;              //      the chip's CCCR interrupt enable (bits 7-0) and pending (15-8)
    uint32_t unprompted_failures;               //  reads no frame was announced for that failed
    uint32_t bad_by_reason[WIFI_BAD_REASONS];   //  bad_frames by WIFI_BAD_*
    uint32_t last_bad_reason;
    uint32_t last_bad_length;                   //  the bytes of it read, from its SDPCM header on
    uint8_t last_bad_frame[WIFI_BAD_FRAME_KEPT];//  the first of them, zero past last_bad_length
    char version[WIFI_VERSION_LENGTH];          //  the firmware's "ver", NUL-terminated
    char capabilities[WIFI_CAPABILITIES_LENGTH];//  its "cap": space-separated words
} WiFiStatusReply;
