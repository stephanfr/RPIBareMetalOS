// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <optional>

#include "devices/wifi_join.h"
#include "devices/wifi_scan.h"
#include "uapi/inspection.h"
#include "uapi/wifi.h"

//  The kernel's side of the WiFi driver.  When a driver posts that its chip is ready, the WiFi task reads the firmware
//      from the boot partition and loads it through the wifi channel (uapi/wifi.h), then starts it.  Each driver the
//      program manager starts posts again, so a restarted driver gets the firmware again.  A missing image or NVRAM
//      stops the driver, logged once; a call that times out restarts it.
//
//  Once a join succeeds, or /wifi.txt names a network at boot, the network is wanted until `wifi leave`: the WiFi task
//      joins it whenever the firmware starts, restarts included, and again when the link is lost, backing off while
//      joins fail.  The kernel keeps the passphrase for that, in memory only, and never logs it.
//
//  The link carries wlan0's frames.  Each time it comes up wlan0 asks for a lease by DHCP, unless configured by hand or
//      still holding one; a join or a leave asked for releases the lease first.

constexpr const char *WIFI_FIRMWARE_IMAGE_PATH = "/firmware/brcmfmac43455-sdio.bin";
constexpr const char *WIFI_FIRMWARE_NVRAM_PATH = "/firmware/brcmfmac43455-sdio.txt";
constexpr const char *WIFI_FIRMWARE_CLM_PATH = "/firmware/brcmfmac43455-sdio.clm_blob";

typedef enum class WiFiLoadState : uint32_t
{
    IDLE = WIFI_LOAD_IDLE,
    LOADING = WIFI_LOAD_LOADING,
    RUNNING = WIFI_LOAD_RUNNING,
    FAILED = WIFI_LOAD_FAILED,              //  the driver refused a file or the start, or a call failed
    NO_FIRMWARE = WIFI_LOAD_NO_FIRMWARE,    //  the driver was stopped
} WiFiLoadState;

struct WiFiLoadStatus
{
    WiFiLoadState state;
    const char *file;           //  the one that was missing or failed, or null
    const char *problem;        //  what went wrong, or null
    int32_t error;              //  WIFI_* from the driver, or CHANNEL_* from the call
    uint32_t detail;
    uint32_t loads;             //  started since boot
    uint64_t load_ms;           //  the last one's time, to START's answer
    bool clm_loaded;
};

typedef enum class WiFiScanStatus : uint32_t
{
    DONE = 0,           //  the results are in; 'outcome' says how the scan ended
    NOT_RUNNING,        //  no driver, or its firmware isn't running
    REFUSED,            //  the driver refused the scan; 'error' is its WIFI_*
    CALL_FAILED,        //  'error' is the CHANNEL_*; a call that timed out restarted the driver
    BAD_REPLY,          //  the driver's answer made no sense
} WiFiScanStatus;

typedef enum class WiFiJoinStatus : uint32_t
{
    JOINED = 0,
    NOT_RUNNING,        //  no driver, or its firmware isn't running
    SCAN_FAILED,        //  the scan before the join: 'scan' says why
    CANNOT_JOIN,        //  the network found is one the driver can't join, or wasn't found: 'choice' says which
    REFUSED,            //  the driver refused the join: 'error' is its WIFI_*, 'detail' the step
    CALL_FAILED,        //  'error' is the CHANNEL_*; a call that timed out restarted the driver
    BAD_REPLY,
    FAILED,             //  the firmware's join failed: 'link' says how
    NO_ANSWER,          //  the driver never said how the join went, or went away
    SUPERSEDED,         //  another join or a leave came first
} WiFiJoinStatus;

struct WiFiScanReport
{
    WiFiScanStatus status;
    int32_t error;
    uint32_t outcome;           //  WIFI_SCAN_*
    int32_t firmware_status;
    uint32_t count;             //  entries returned, after any impossible ones are dropped
    uint32_t results;           //  reports from the firmware, duplicates included
    uint32_t dropped;
    uint64_t elapsed_ms;
};

struct WiFiJoinReport
{
    WiFiJoinStatus status;
    int32_t error;
    uint32_t detail;
    WiFiScanReport scan;
    WiFiJoinChoice choice;
    WiFiScanEntry network;      //  the scan's entry the join chose from
    WiFiLinkPost link;          //  the driver's word on the join, when it gave one
    uint64_t elapsed_ms;
};

struct WiFiLinkStatus
{
    uint32_t state;             //  WIFI_LINK_*, from the driver's last post
    uint32_t cause;             //  WIFI_CAUSE_*, when down
    uint32_t changes;           //  posts since boot
    bool wanted;                //  a network to join again: 'ssid'
    char ssid[WIFI_SSID_LENGTH + 1];    //  printable
    uint32_t band;              //  the band its joins require, WIFI_BAND_*; 0 for none
    uint32_t preferred_band;    //  for joins that require none; 0 for none
    uint32_t failures;          //  joins of it that failed in a row
    uint64_t retry_in_ms;       //  until the next, when one is due; 0 for none
};

//  Once at boot, after InitializeChannels(): listens on the wifi channel.

void InitializeWiFi();

//  Once, after the task manager runs.  Starts no task on a board without a chip.

bool StartWiFiTask();

//  The country the next start sets: two letters, or empty for the firmware's default.

void SetWiFiCountry(const char *country);

WiFiLoadStatus GetWiFiLoadStatus();

//  Whether the driver's chip has answered, and takes requests.

bool WiFiServed();

//  What the driver says of the chip and its firmware: its text ends in a NUL and its counts are within its arrays, but the values
//      are the driver's.  Nothing if it doesn't answer.

minstd::optional<WiFiStatusReply> AskWiFiStatus();

//  Scans and waits for the firmware to finish, up to about 25 s, then returns up to 'capacity' entries, one per BSSID,
//      strongest first.  With an SSID the probes also ask for it by name, which finds it if hidden.  One scan at a
//      time: a second caller waits for the first.

WiFiScanReport WiFiScan(const char *ssid, size_t ssid_length, WiFiScanEntry *entries, uint32_t capacity);

//  Scans for the network, chooses its security and BSS, joins it and waits for the outcome, up to about 30 s.  'band'
//      (WIFI_BAND_*) is required of this join and its rejoins; with 0 they take the preferred band when the network is
//      on it, and the strongest BSS otherwise.  A network joined is wanted from then on; a join that fails forgets the
//      network wanted before.  One join at a time.  The address comes after, by DHCP.

WiFiJoinReport WiFiJoin(const char *ssid, size_t ssid_length, const char *passphrase, size_t passphrase_length, uint32_t band = 0);

//  WIFI_BAND_*, or 0 for none.  /wifi.txt's "band" sets it at boot.

void SetWiFiPreferredBand(uint32_t band);
uint32_t GetWiFiPreferredBand();

//  Forgets the network wanted, and disassociates; false if there was no driver to tell.

bool WiFiLeave();

WiFiLinkStatus GetWiFiLinkStatus();

//  Once at boot, with the boot partition mounted: starts WiFi and joins the network /wifi.txt names, if there is one.

void JoinWiFiAtBoot();

//  Why it didn't do what it was to.

const char *Problem(const WiFiScanReport &report);
const char *Problem(const WiFiJoinReport &report);
