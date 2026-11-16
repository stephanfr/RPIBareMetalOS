// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Scanning with the firmware's "escan": the request, the results its ESCAN_RESULT events carry (bss_info records,
//      little-endian), their chanspecs and security elements, and a table of what was found, one entry per BSSID.
//      Layouts as OpenBSD's bwfmreg.h gives them (bwfm_escan_params_v0, bwfm_escan_results, bwfm_bss_info); the
//      chanspec encodings are the firmware's two, "d11n" (io type 1) and "d11ac" (io type 2).  Pure: host-tested.
//
//      length = ScanWriteRequest(params, sizeof(params), sync_id, ssid, ssid_length);    //  then SET_VAR "escan"
//      ScanAddResults(&table, event.data, event.data_length, sync_id, io_type);           //  per PARTIAL result

#include <stdint.h>

#include "wifi.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define SCAN_REQUEST_SIZE               72      /* with no SSID to probe for */
#define SCAN_REQUEST_MAX                (SCAN_REQUEST_SIZE + 2 * 36)
#define SCAN_BSS_INFO_SIZE              128     /* the fixed part; its elements follow at its own offset */

#define SCAN_IO_TYPE_D11N               1
#define SCAN_IO_TYPE_D11AC              2

#define SCAN_OK                         0
#define SCAN_MALFORMED                  -1
#define SCAN_OTHER_SCAN                 -2      /* results for a sync id that isn't ours */

typedef struct ScanTable
{
    WiFiScanEntry entries[WIFI_MAX_SCAN_ENTRIES];
    uint32_t count;
    uint32_t results;                   //  bss_info records added, duplicates included
    uint32_t dropped;
} ScanTable;

//  The escan parameters to start an active scan of every channel the country allows; with an SSID, its probes ask for
//      that network by name as well, so a hidden one answers.  The bytes written, or 0 if they don't fit.

uint32_t ScanWriteRequest(uint8_t *out, uint32_t capacity, uint16_t sync_id, const char *ssid, uint32_t ssid_length);

//  The control channel, band and width a chanspec names.

void ScanDecodeChanspec(uint16_t chanspec, uint32_t io_type, uint8_t *channel, uint8_t *band, uint8_t *bandwidth_mhz);

//  WIFI_SECURITY_* from a beacon's capability field and its information elements.

uint32_t ScanSecurity(uint16_t capability, const uint8_t *elements, uint32_t length);

//  One bss_info record of 'length' bytes into an entry.

int ScanParseBss(const uint8_t *bss, uint32_t length, uint32_t io_type, WiFiScanEntry *entry);

void ScanTableClear(ScanTable *table);

//  Keeps the stronger report of a BSSID, and with the table full replaces the weakest entry if this one is stronger.

void ScanTableAdd(ScanTable *table, const WiFiScanEntry *entry);

//  An escan results payload (an ESCAN_RESULT event's data) into the table.  Records before a malformed one are kept.

int ScanAddResults(ScanTable *table, const uint8_t *data, uint32_t length, uint16_t sync_id, uint32_t io_type);

#ifdef __cplusplus
}
#endif
