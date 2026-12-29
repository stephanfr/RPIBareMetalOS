// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The WiFi driver: the CYW43455 on the Pi 4 and Pi 5, through its SDIO controller (sdio.h) and the chip's backplane
//      (backplane.h, chip.h).  It serves the wifi channel (wifi.h) once the chip answers, posts that it is ready, and
//      takes the firmware the kernel sends: the image into the chip's RAM as it arrives, the NVRAM and the CLM blob
//      kept until START boots the firmware (firmware.h) and sets it up over its bus (bus.h).  Once the firmware runs
//      the driver polls the bus, so the firmware's frames keep draining, and its events reach the scan (scan.h) and
//      the link (join.h).  The firmware's supplicant does WPA2's handshake.  While the link is up, Ethernet frames move
//      between the firmware's data channel and the channel's packet rings (frames.h), and the kernel, or the client that
//      has the rings, is told of the link and the MAC (ring_server.h).
//
//  The kernel set the pins and cycled the chip's power before starting this driver, where it can.  A killed driver
//      leaves the chip in any state; its successor resets the SDIO card and starts again from CMD0.

#include "backplane.h"
#include "bus.h"
#include "chip.h"
#include "events.h"
#include "firmware.h"
#include "frames.h"
#include "join.h"
#include "nvram.h"
#include "ring_server.h"
#include "scan.h"
#include "sdio.h"
#include "start_information.h"
#include "system_calls.h"
#include "user_string.h"
#include "wifi.h"

static_assert((BUS_BAD_REASONS == WIFI_BAD_REASONS) && (BUS_BAD_HEADER == WIFI_BAD_HEADER) &&
               (BUS_BAD_SUPERFRAME == WIFI_BAD_SUPERFRAME) && (BUS_BAD_FRAME_KEPT == WIFI_BAD_FRAME_KEPT),
               "the bus's bad-frame reasons are the status reply's");

#define BRING_UP_ATTEMPTS               3
#define CONTROL_TIMEOUT_MS              1000
#define POLL_INTERVAL_US                20000   /* the tick that times scans and joins */
#define LINK_UP_POLL_INTERVAL_US        2000    /* while joined, if the chip's interrupt couldn't be enabled */
#define NEXT_PASS_US                    1       /* frames were left behind: a request may come first, but nothing else */
#define CREDIT_POLL_US                  1000    /* frames to send wait for credit, which comes only with the chip's */
#define INTERRUPT_FUNCTIONS             ((1u << 1) | (1u << 2))
#define MAX_IDLE_INTERRUPTS             1000    /* in a row with the chip raising nothing: a stuck line */
#define MISSED_POLLING_US               5000000 /* after an interrupt that never came, poll as if there were none */
#define ETHERNET_MTU                    1500
#define ETHERTYPE_OFFSET                12
#define ETHERTYPE_BROADCOM_EVENT        0x886C
#define MAX_POLL_FAILURES               10

//  Dwell times as both OpenBSD and Plan 9 set them, in ms; the firmware ends a scan of every channel in a few seconds.

#define SCAN_CHANNEL_TIME_MS            40
#define SCAN_UNASSOC_TIME_MS            40
#define SCAN_PASSIVE_TIME_MS            120
#define SCAN_POLL_LIMIT                 1000    /* ticks, ~20 s, before the driver gives up on a scan */
#define DISASSOCIATE_DRAIN_POLLS        5

//  The NVRAM keeps this much at the top of RAM, so an image can never run into it.

#define NVRAM_RESERVE                   (WIFI_MAX_NVRAM + 64)

//  The CLM blob goes to the firmware in pieces, OpenBSD's way (bwfm_process_blob).

#define CLM_PIECE                       1400
#define CLM_HEADER                      12
#define DLOAD_BEGIN                     0x0002
#define DLOAD_END                       0x0004
#define DLOAD_HANDLER_VERSION_1         0x1000
#define DLOAD_TYPE_CLM                  2

//  Where the chip's interrupt stood when a poll found it raised: SDHCI registers, then the chip's CCCR.

typedef struct InterruptSnapshot
{
    uint32_t host_state;
    uint32_t host_flags;
    uint32_t host_mask;
    uint32_t host_enable;
    uint32_t card_interrupts;           //  CCCR interrupt enable in bits 7-0, pending in 15-8
} InterruptSnapshot;

typedef struct WiFi
{
    Sdio sdio;
    Backplane backplane;
    Chip chip;
    Bus bus;
    uint32_t state;                     //  WIFI_FIRMWARE_*
    int32_t error;
    uint32_t detail;
    uint32_t loaded;                    //  of the image, so far
    uint32_t total;
    uint32_t reset_vector;
    uint32_t nvram_length;              //  condensed
    uint32_t clm_length;
    uint32_t clm_total;
    int save_restore;
    int32_t supplicant;                 //  as WiFiStatusReply.supplicant
    uint8_t mac[PACKET_RING_MAC_LENGTH];
    char country[WIFI_COUNTRY_LENGTH];
    char version[WIFI_VERSION_LENGTH];
    char capabilities[WIFI_CAPABILITIES_LENGTH];
    uint32_t io_type;                   //  the chanspec encoding, SCAN_IO_TYPE_*
    uint32_t scan_version;              //  the firmware's "scan_ver"; 0 when it has none
    uint32_t scan_outcome;              //  WIFI_SCAN_*
    int32_t scan_status;                //  the firmware's last escan status
    uint32_t scans;
    uint16_t scan_sync;
    uint32_t scan_polls;
    int scan_done;                      //  to post
    uint32_t malformed_events;
    Link link;
    uint32_t ssid_length;               //  of the last join
    char ssid[WIFI_SSID_LENGTH];
    uint32_t channel;
    FrameRings rings;
    RingServer server;
    uint32_t data_dropped;              //  received with the link down
    uint32_t transmit_drops;            //  the kernel's frames not sent: the link down, or the bus failed
    int awaiting_credit;                //  the last Transmit() left frames in the ring
    int card_interrupt;                 //  the chip's interrupt is enabled and routed to the channel
    uint32_t card_interrupts;
    uint32_t missed_interrupts;         //  a timeout found the chip raising something
    uint64_t last_missed_us;
    uint32_t idle_interrupts;           //  in a row
    uint32_t other_wakes;
    InterruptSnapshot missed;           //  taken before the poll that found the last miss
} WiFi;

static WiFi wifi;
static uint32_t chunk[WIFI_MAX_CHUNK / 4];
static uint32_t nvram[NVRAM_RESERVE / 4];
static uint8_t clm[WIFI_MAX_CLM];
static uint8_t clm_piece[CLM_HEADER + CLM_PIECE];
static WiFiStatusReply status_reply;
static ScanTable scan_table;

//  Only the first attempt runs the bus at high speed: a chip that fails at 50 MHz may still come up at 25.

static int BringUp(int high_speed)
{
    for (int attempt = 0; attempt < BRING_UP_ATTEMPTS; attempt++)
    {
        BackplaneInitialize(&wifi.backplane, &wifi.sdio);

        if ((wifi.sdio.Initialize(high_speed && (attempt == 0)) == SDHCI_OK) && (wifi.sdio.EnableFunction(1, 1000) == SDHCI_OK) &&
            (BackplaneRequestAlp(&wifi.backplane) == SDHCI_OK) && (ChipAttach(&wifi.chip, &wifi.backplane) == SDHCI_OK) &&
            (FirmwarePrepare(&wifi.chip, &wifi.sdio) == FIRMWARE_OK))
        {
            return SDHCI_OK;
        }

        SdhciHost::SleepMs(100);
    }

    return SDHCI_FAILED;
}

static int32_t Fail(int32_t error, uint32_t detail)
{
    wifi.state = WIFI_FIRMWARE_FAILED;
    wifi.error = error;
    wifi.detail = detail;

    return error;
}

static int32_t FirmwareError(int result)
{
    switch (result)
    {
    case FIRMWARE_VERIFY_FAILED:
        return WIFI_VERIFY_FAILED;
    case FIRMWARE_TOO_LARGE:
        return WIFI_TOO_LARGE;
    case FIRMWARE_NO_HT_CLOCK:
    case FIRMWARE_NO_FUNCTION_2:
        return WIFI_FIRMWARE_DID_NOT_START;
    default:
        return WIFI_BUS_FAILED;
    }
}

//  Image chunks go into RAM in order; a chunk at offset 0 starts the image again.

static int32_t LoadImage(const WiFiLoadRequest *request, uint32_t length, uint32_t *detail)
{
    if (wifi.state == WIFI_FIRMWARE_RUNNING)
    {
        return WIFI_OUT_OF_ORDER;
    }

    if (request->total > WIFI_MAX_FIRMWARE)
    {
        return WIFI_TOO_LARGE;
    }

    if (request->offset == 0)
    {
        wifi.state = WIFI_FIRMWARE_LOADING;
        wifi.loaded = 0;
        wifi.total = request->total;
        wifi.error = WIFI_SUCCESS;
        wifi.detail = 0;
    }
    else if ((wifi.state != WIFI_FIRMWARE_LOADING) || (request->offset != wifi.loaded) || (request->total != wifi.total))
    {
        return WIFI_OUT_OF_ORDER;
    }

    //  Only the last chunk may end off a word; it is padded with zeros.

    const int last = (request->offset + length == request->total);

    if ((length == 0) || (((length % 4) != 0) && !last) || ((request->offset == 0) && (length < 4)))
    {
        return WIFI_BAD_REQUEST;
    }

    const uint32_t padded = (length + 3) & ~3u;

    memset((uint8_t *)chunk + length, 0, padded - length);

    if (request->offset == 0)
    {
        wifi.reset_vector = chunk[0];
    }

    const int written = FirmwareWrite(&wifi.chip, request->offset, chunk, padded, NVRAM_RESERVE, detail);

    if (written != FIRMWARE_OK)
    {
        return Fail(FirmwareError(written), *detail);
    }

    wifi.loaded += length;

    return WIFI_SUCCESS;
}

static int32_t Load(const WiFiLoadRequest *request, uint64_t data_length, uint64_t page, uint32_t *detail)
{
    if ((data_length > WIFI_MAX_CHUNK) || (request->offset > request->total) || (data_length > request->total - request->offset))
    {
        return WIFI_BAD_REQUEST;
    }

    const uint32_t length = (uint32_t)data_length;

    memcpy(chunk, (const void *)(page + CHANNEL_DATA_OFFSET), length);

    switch (request->file)
    {
    case WIFI_FILE_FIRMWARE:
        return LoadImage(request, length, detail);

    case WIFI_FILE_NVRAM:
        if ((request->offset != 0) || (length != request->total))
        {
            return WIFI_BAD_REQUEST;
        }

        if (length > WIFI_MAX_NVRAM)
        {
            return WIFI_TOO_LARGE;
        }

        wifi.nvram_length = NvramCondense((const uint8_t *)chunk, length, (uint8_t *)nvram, sizeof(nvram));

        return (wifi.nvram_length != 0) ? WIFI_SUCCESS : WIFI_TOO_LARGE;

    case WIFI_FILE_CLM:
        if (request->total > WIFI_MAX_CLM)
        {
            return WIFI_TOO_LARGE;
        }

        if (request->offset == 0)
        {
            wifi.clm_length = 0;
            wifi.clm_total = request->total;
        }
        else if ((request->offset != wifi.clm_length) || (request->total != wifi.clm_total))
        {
            return WIFI_OUT_OF_ORDER;
        }

        memcpy(clm + request->offset, chunk, length);
        wifi.clm_length += length;

        return WIFI_SUCCESS;

    default:
        return WIFI_BAD_REQUEST;
    }
}

static int SetUint32(const char *name, uint32_t value)
{
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};

    return BusSetVariable(&wifi.bus, name, bytes, sizeof(bytes), 0, CONTROL_TIMEOUT_MS);
}

static int SetCommand(uint32_t command, uint32_t value)
{
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};

    return BusCommand(&wifi.bus, command, 1, bytes, sizeof(bytes), 0, 0, 0, CONTROL_TIMEOUT_MS);
}

static uint32_t Little32(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

//  For the passphrase: stores the compiler can't drop as dead.

static void Wipe(void *memory, uint32_t length)
{
    volatile uint8_t *bytes = (volatile uint8_t *)memory;

    for (uint32_t i = 0; i < length; i++)
    {
        bytes[i] = 0;
    }
}

static int LoadClm(void)
{
    for (uint32_t offset = 0; offset < wifi.clm_length; offset += CLM_PIECE)
    {
        const uint32_t remaining = wifi.clm_length - offset;
        const uint32_t length = (remaining < CLM_PIECE) ? remaining : CLM_PIECE;
        const uint32_t flags = DLOAD_HANDLER_VERSION_1 | ((offset == 0) ? DLOAD_BEGIN : 0) | ((remaining <= CLM_PIECE) ? DLOAD_END : 0);

        memset(clm_piece, 0, CLM_HEADER);
        clm_piece[0] = (uint8_t)flags;
        clm_piece[1] = (uint8_t)(flags >> 8);
        clm_piece[2] = DLOAD_TYPE_CLM;
        clm_piece[4] = (uint8_t)length;
        clm_piece[5] = (uint8_t)(length >> 8);
        memcpy(clm_piece + CLM_HEADER, clm + offset, length);

        if (BusSetVariable(&wifi.bus, "clmload", clm_piece, CLM_HEADER + length, 0, CONTROL_TIMEOUT_MS) != BUS_OK)
        {
            return BUS_FAILED;
        }
    }

    return BUS_OK;
}

//  The country as Circle sets it: the code twice, around a revision of -1 for the firmware's own choice.

static int SetCountry(const char *country)
{
    uint8_t value[12];

    memset(value, 0, sizeof(value));
    value[0] = (uint8_t)country[0];
    value[1] = (uint8_t)country[1];
    memset(value + 4, 0xFF, 4);
    value[8] = (uint8_t)country[0];
    value[9] = (uint8_t)country[1];

    return BusSetVariable(&wifi.bus, "country", value, sizeof(value), 0, CONTROL_TIMEOUT_MS);
}

//  The firmware is running: give it its regulatory data and settings, and read back what it is.

//  Events, the scan's settings, then the radio up: the order both OpenBSD and Plan 9 use.  The firmware takes WLC_UP
//      with a value of 1, as OpenBSD sends it.

static const uint32_t EVENTS[] = {EVENT_SET_SSID, EVENT_AUTH,         EVENT_DEAUTH, EVENT_DEAUTH_IND, EVENT_ASSOC,        EVENT_REASSOC,
                                  EVENT_DISASSOC, EVENT_DISASSOC_IND, EVENT_LINK,   EVENT_PSK_SUP,    EVENT_ESCAN_RESULT};

//  OpenBSD's preference among the BSSs of a network: the strongest, with 8 dB of favour for 5 GHz.

static const uint8_t JOIN_PREFERENCE[] = {4, 2, 8, 1, 1, 2, 0, 0};

static int32_t Prepare(void)
{
    uint8_t mask[EVENT_MASK_LENGTH];
    uint8_t value[4];

    memset(mask, 0, sizeof(mask));

    for (uint32_t i = 0; i < sizeof(EVENTS) / sizeof(EVENTS[0]); i++)
    {
        EventMaskEnable(mask, EVENTS[i]);
    }

    if (BusSetVariable(&wifi.bus, "event_msgs", mask, sizeof(mask), 0, CONTROL_TIMEOUT_MS) != BUS_OK)
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_EVENTS);
    }

    if ((SetCommand(BCDC_COMMAND_SET_SCAN_CHANNEL_TIME, SCAN_CHANNEL_TIME_MS) != BUS_OK) ||
        (SetCommand(BCDC_COMMAND_SET_SCAN_UNASSOC_TIME, SCAN_UNASSOC_TIME_MS) != BUS_OK) ||
        (SetCommand(BCDC_COMMAND_SET_SCAN_PASSIVE_TIME, SCAN_PASSIVE_TIME_MS) != BUS_OK) || (SetCommand(BCDC_COMMAND_SET_PASSIVE_SCAN, 0) != BUS_OK))
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_SCAN_SETTINGS);
    }

    if (SetCommand(BCDC_COMMAND_UP, 1) != BUS_OK)
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_UP);
    }

    memset(value, 0, sizeof(value));

    if (BusCommand(&wifi.bus, BCDC_COMMAND_GET_VERSION, 0, value, sizeof(value), value, sizeof(value), 0, CONTROL_TIMEOUT_MS) != BUS_OK)
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_IO_TYPE);
    }

    wifi.io_type = Little32(value);

    if ((wifi.io_type != SCAN_IO_TYPE_D11N) && (wifi.io_type != SCAN_IO_TYPE_D11AC))
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_IO_TYPE);
    }

    //  Firmware with "scan_ver" takes a newer escan layout (OpenBSD's v2), which this driver doesn't write.

    memset(value, 0, sizeof(value));
    wifi.scan_version = (BusGetVariable(&wifi.bus, "scan_ver", value, sizeof(value), 0, CONTROL_TIMEOUT_MS) == BUS_OK) ? Little32(value) : 0;

    //  A preference the firmware doesn't take leaves it its own.

    BusSetVariable(&wifi.bus, "join_pref", JOIN_PREFERENCE, sizeof(JOIN_PREFERENCE), 0, CONTROL_TIMEOUT_MS);

    return WIFI_SUCCESS;
}

static int32_t Configure(const WiFiStartRequest *request)
{
    if ((wifi.clm_length > 0) && ((wifi.clm_length != wifi.clm_total) || (LoadClm() != BUS_OK)))
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_CLM);
    }

    //  Frames one at a time: the driver reads no superframes.  Older firmware lacks the variable, which is no matter.

    SetUint32("bus:txglom", 0);

    //  Every multicast frame: IPv6 neighbour discovery joins groups the firmware has no list of.  Failure costs only
    //      IPv6, so it is ignored.

    SetUint32("allmulti", 1);

    if (request->mac_valid && (BusSetVariable(&wifi.bus, "cur_etheraddr", request->mac, PACKET_RING_MAC_LENGTH, 0, CONTROL_TIMEOUT_MS) != BUS_OK))
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_MAC);
    }

    if ((request->country[0] != '\0') && (SetCountry(request->country) != BUS_OK))
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_COUNTRY);
    }

    if ((SetUint32("mpc", 0) != BUS_OK) || (SetCommand(BCDC_COMMAND_SET_PM, 0) != BUS_OK))
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_POWER_SAVE);
    }

    const int32_t prepared = Prepare();

    if (prepared != WIFI_SUCCESS)
    {
        return prepared;
    }

    if (BusGetVariable(&wifi.bus, "ver", (uint8_t *)wifi.version, sizeof(wifi.version) - 1, 0, CONTROL_TIMEOUT_MS) != BUS_OK)
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_VERSION);
    }

    if (BusGetVariable(&wifi.bus, "cap", (uint8_t *)wifi.capabilities, sizeof(wifi.capabilities) - 1, 0, CONTROL_TIMEOUT_MS) != BUS_OK)
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_CAPABILITIES);
    }

    if (BusGetVariable(&wifi.bus, "cur_etheraddr", wifi.mac, sizeof(wifi.mac), 0, CONTROL_TIMEOUT_MS) != BUS_OK)
    {
        return Fail(WIFI_CONTROL_FAILED, WIFI_STEP_READ_MAC);
    }

    //  "cap" can't settle this: the 7.45.241 image has the supplicant built in but no "idsup" word to report.

    uint8_t sup_wpa[4];
    int32_t sup_wpa_status = 0;
    const int asked = BusGetVariable(&wifi.bus, "sup_wpa", sup_wpa, sizeof(sup_wpa), &sup_wpa_status, CONTROL_TIMEOUT_MS);

    wifi.supplicant = (asked == BUS_OK) ? 1 : ((asked == BUS_REFUSED) && (sup_wpa_status < 0)) ? sup_wpa_status : 0;

    wifi.version[sizeof(wifi.version) - 1] = '\0';
    wifi.capabilities[sizeof(wifi.capabilities) - 1] = '\0';
    memcpy(wifi.country, request->country, sizeof(wifi.country));
    wifi.country[sizeof(wifi.country) - 1] = '\0';
    wifi.state = WIFI_FIRMWARE_RUNNING;

    return WIFI_SUCCESS;
}

static void FinishScan(uint32_t outcome, int32_t status)
{
    wifi.scan_outcome = outcome;
    wifi.scan_status = status;
    wifi.scan_done = 1;
}

//  Called from inside BusPoll(), so it makes no control request.  A scan ends with an ESCAN_RESULT whose status isn't
//      PARTIAL: SUCCESS when it ran its course.

static void OnEvent(void *context, const uint8_t *frame, uint32_t length)
{
    Event event;

    (void)context;

    if (EventParse(frame, length, &event) != EVENT_OK)
    {
        wifi.malformed_events++;
        return;
    }

    if (event.type != EVENT_ESCAN_RESULT)
    {
        LinkEvent(&wifi.link, &event);
        return;
    }

    if (wifi.scan_outcome != WIFI_SCAN_RUNNING)
    {
        return;
    }

    if (event.status == EVENT_STATUS_PARTIAL)
    {
        ScanAddResults(&scan_table, event.data, event.data_length, wifi.scan_sync, wifi.io_type);
        return;
    }

    if ((event.data_length >= 12) && ((uint16_t)(event.data[8] | (event.data[9] << 8)) != wifi.scan_sync))
    {
        return;
    }

    FinishScan((event.status == EVENT_STATUS_SUCCESS) ? WIFI_SCAN_COMPLETE : WIFI_SCAN_FAILED, (int32_t)event.status);
}

//  Called from inside BusPoll().  The firmware may send an event on the data channel too.

static void OnData(void *context, const uint8_t *frame, uint32_t length)
{
    if ((length >= PACKET_RING_MIN_FRAME) &&
        ((((uint32_t)frame[ETHERTYPE_OFFSET] << 8) | frame[ETHERTYPE_OFFSET + 1]) == ETHERTYPE_BROADCOM_EVENT))
    {
        OnEvent(context, frame, length);
        return;
    }

    if ((wifi.link.state != WIFI_LINK_UP) || wifi.server.detached)
    {
        wifi.data_dropped++;
        return;
    }

    FramesPut(&wifi.rings, frame, length);
}

//  The frames to send, while the firmware's credit lasts; the rest wait for the next poll.  With the link down they
//      are dropped, so the ring never holds frames for a network that has gone.

static void Transmit(void)
{
    const uint8_t *frame;
    uint32_t length;

    wifi.awaiting_credit = 0;

    if (wifi.server.detached)
    {
        return;
    }

    while (FramesPeek(&wifi.rings, &frame, &length))
    {
        if (wifi.link.state == WIFI_LINK_UP)
        {
            const int result = BusSendData(&wifi.bus, frame, length);

            if (result == BUS_TIMED_OUT)
            {
                wifi.awaiting_credit = 1;
                return;
            }

            wifi.transmit_drops += (result == BUS_OK) ? 0 : 1;
        }
        else
        {
            wifi.transmit_drops++;
        }

        FramesConsume(&wifi.rings);
    }
}

static int32_t Scan(const WiFiScanRequest *request)
{
    uint8_t params[SCAN_REQUEST_MAX];
    int32_t status = 0;

    if (wifi.state != WIFI_FIRMWARE_RUNNING)
    {
        return WIFI_NOT_RUNNING;
    }

    if (wifi.scan_version != 0)
    {
        return WIFI_UNSUPPORTED;
    }

    if ((wifi.scan_outcome == WIFI_SCAN_RUNNING) || (wifi.link.state == WIFI_LINK_JOINING))
    {
        return WIFI_BUSY;
    }

    if (request->ssid_length > WIFI_SSID_LENGTH)
    {
        return WIFI_BAD_REQUEST;
    }

    const uint16_t sync = (uint16_t)(wifi.scans + 1);
    const uint32_t length = ScanWriteRequest(params, sizeof(params), sync, request->ssid, request->ssid_length);

    //  Results can arrive while the request is still being answered.

    ScanTableClear(&scan_table);
    wifi.scans++;
    wifi.scan_sync = sync;
    wifi.scan_polls = 0;
    wifi.scan_status = 0;
    wifi.scan_outcome = WIFI_SCAN_RUNNING;

    if (BusSetVariable(&wifi.bus, "escan", params, length, &status, CONTROL_TIMEOUT_MS) != BUS_OK)
    {
        wifi.scan_outcome = WIFI_SCAN_FAILED;
        wifi.scan_status = status;
        return WIFI_CONTROL_FAILED;
    }

    return WIFI_SUCCESS;
}

static int AnyBss(const uint8_t bssid[PACKET_RING_MAC_LENGTH])
{
    uint8_t any = 0;

    for (uint32_t i = 0; i < PACKET_RING_MAC_LENGTH; i++)
    {
        any |= bssid[i];
    }

    return any == 0;
}

static int Disassociate(void)
{
    return BusCommand(&wifi.bus, BCDC_COMMAND_DISASSOC, 1, 0, 0, 0, 0, 0, CONTROL_TIMEOUT_MS);
}

//  OpenBSD's order (bwfm_connect), with the supplicant on for WPA2 and the passphrase handed to it.  Firmware without
//      the "join" iovar takes SET_SSID.  Events can arrive while the join is being sent, so the link is joining first.

static int32_t Join(const WiFiJoinRequest *request, uint32_t *detail)
{
    uint8_t params[JOIN_PARAMS_SIZE];
    uint8_t pmk[JOIN_PMK_SIZE];
    const int secure = (request->security == WIFI_JOIN_WPA2_PSK);

    if (wifi.state != WIFI_FIRMWARE_RUNNING)
    {
        return WIFI_NOT_RUNNING;
    }

    if (wifi.scan_outcome == WIFI_SCAN_RUNNING)
    {
        return WIFI_BUSY;
    }

    if ((request->ssid_length == 0) || (request->ssid_length > WIFI_SSID_LENGTH) || (request->security > WIFI_JOIN_WPA2_PSK) ||
        (request->passphrase_length > WIFI_PASSPHRASE_LENGTH) ||
        (secure && (JoinWritePmk(pmk, request->passphrase, request->passphrase_length) == 0)))
    {
        return WIFI_BAD_REQUEST;
    }

    //  Leaving the old link quietly, the join's post says what became of it.  The disassociation's events are drained
    //      here, where a link that has left ignores them; any that come later are recognised by their BSSID.

    if (wifi.link.state != WIFI_LINK_DOWN)
    {
        LinkDepart(&wifi.link);
        Disassociate();

        for (uint32_t i = 0; i < DISASSOCIATE_DRAIN_POLLS; i++)
        {
            SdhciHost::SleepMs(POLL_INTERVAL_US / 1000);
            BusPoll(&wifi.bus);
        }
    }

    int32_t result = WIFI_SUCCESS;

    if ((SetCommand(BCDC_COMMAND_SET_INFRA, 1) != BUS_OK) || (SetUint32("auth", 0) != BUS_OK) ||
        (SetUint32("wsec", secure ? JoinWsec(request->ciphers) : 0) != BUS_OK) ||
        (SetUint32("wpa_auth", secure ? JOIN_WPA_AUTH_WPA2_PSK : 0) != BUS_OK) || ((SetUint32("sup_wpa", secure ? 1 : 0) != BUS_OK) && secure))
    {
        *detail = WIFI_STEP_JOIN_SECURITY;
        result = WIFI_CONTROL_FAILED;
    }
    else
    {
        //  Firmware without management frame protection refuses "mfp", which is no matter.

        SetUint32("mfp", 0);

        if (secure && (BusCommand(&wifi.bus, BCDC_COMMAND_SET_WSEC_PMK, 1, pmk, sizeof(pmk), 0, 0, 0, CONTROL_TIMEOUT_MS) != BUS_OK))
        {
            *detail = WIFI_STEP_JOIN_KEY;
            result = WIFI_CONTROL_FAILED;
        }
    }

    Wipe(pmk, sizeof(pmk));

    if (result != WIFI_SUCCESS)
    {
        return result;
    }

    memcpy(wifi.ssid, request->ssid, request->ssid_length);
    wifi.ssid_length = request->ssid_length;
    LinkJoin(&wifi.link, secure);

    const uint8_t *bssid = AnyBss(request->bssid) ? 0 : request->bssid;

    if (BusSetVariable(&wifi.bus, "join", params, JoinWriteParams(params, request->ssid, request->ssid_length, bssid), 0, CONTROL_TIMEOUT_MS) !=
        BUS_OK)
    {
        uint8_t ssid_params[JOIN_SSID_PARAMS_SIZE];
        const uint32_t length = JoinWriteSsidParams(ssid_params, request->ssid, request->ssid_length, bssid);

        if (BusCommand(&wifi.bus, BCDC_COMMAND_SET_SSID, 1, ssid_params, length, 0, 0, 0, CONTROL_TIMEOUT_MS) != BUS_OK)
        {
            wifi.link.state = WIFI_LINK_DOWN;
            wifi.link.cause = WIFI_CAUSE_FAILED;
            wifi.link.changed = 0;
            *detail = WIFI_STEP_JOIN;
            return WIFI_CONTROL_FAILED;
        }
    }

    *detail = wifi.link.join;

    return WIFI_SUCCESS;
}

static int32_t Leave(uint32_t *detail)
{
    if (wifi.state != WIFI_FIRMWARE_RUNNING)
    {
        return WIFI_NOT_RUNNING;
    }

    const int disassociated = Disassociate();

    LinkLeave(&wifi.link);

    if (disassociated != BUS_OK)
    {
        *detail = WIFI_STEP_LEAVE;
        return WIFI_CONTROL_FAILED;
    }

    return WIFI_SUCCESS;
}

//  Where the link is: the channel from the firmware's chanspec, and the signal.

static void ShowLink(WiFiStatusReply *reply)
{
    uint8_t value[4];
    uint8_t bandwidth_mhz = 0;

    reply->link_state = wifi.link.state;
    reply->link_cause = wifi.link.cause;
    reply->joins = wifi.link.join;
    reply->link_ups = wifi.link.ups;
    reply->link_losses = wifi.link.losses;
    reply->ssid_length = wifi.ssid_length;
    memcpy(reply->ssid, wifi.ssid, sizeof(reply->ssid));
    reply->supplicant_status = wifi.link.supplicant_status;
    reply->supplicant_reason = wifi.link.supplicant_reason;

    if (wifi.link.state != WIFI_LINK_UP)
    {
        return;
    }

    memcpy(reply->bssid, wifi.link.bssid, sizeof(reply->bssid));

    memset(value, 0, sizeof(value));

    if (BusCommand(&wifi.bus, BCDC_COMMAND_GET_RSSI, 0, value, sizeof(value), value, sizeof(value), 0, CONTROL_TIMEOUT_MS) == BUS_OK)
    {
        reply->rssi = (int32_t)Little32(value);
    }

    memset(value, 0, sizeof(value));

    if (BusGetVariable(&wifi.bus, "chanspec", value, sizeof(value), 0, CONTROL_TIMEOUT_MS) == BUS_OK)
    {
        ScanDecodeChanspec((uint16_t)Little32(value), wifi.io_type, &reply->channel, &reply->band, &bandwidth_mhz);
    }
}

static uint32_t ScanResults(uint64_t page, WiFiScanResultsReply *reply, uint32_t *data_length)
{
    memset(reply, 0, sizeof(*reply));

    reply->result = (wifi.state == WIFI_FIRMWARE_RUNNING) ? WIFI_SUCCESS : WIFI_NOT_RUNNING;
    reply->outcome = wifi.scan_outcome;
    reply->firmware_status = wifi.scan_status;
    reply->scans = wifi.scans;
    reply->count = scan_table.count;
    reply->results = scan_table.results;
    reply->dropped = scan_table.dropped;

    *data_length = scan_table.count * (uint32_t)sizeof(WiFiScanEntry);
    memcpy((void *)(page + CHANNEL_DATA_OFFSET), scan_table.entries, *data_length);

    return sizeof(*reply);
}

static int32_t Start(const WiFiStartRequest *request, uint32_t *detail)
{
    if ((wifi.state != WIFI_FIRMWARE_LOADING) || (wifi.total == 0) || (wifi.loaded != wifi.total) || (wifi.nvram_length == 0))
    {
        return WIFI_OUT_OF_ORDER;
    }

    const int booted = FirmwareBoot(&wifi.chip, &wifi.sdio, (const uint8_t *)nvram, wifi.nvram_length, wifi.reset_vector, &wifi.save_restore);

    if (booted != FIRMWARE_OK)
    {
        return Fail(FirmwareError(booted), 0);
    }

    BusInitialize(&wifi.bus, &wifi.sdio, &wifi.backplane, ChipFindCore(&wifi.chip, CORE_SDIO_DEVICE, 0)->base,
                  ChipFindCore(&wifi.chip, CORE_CHIPCOMMON, 0)->base);
    BusSetEventHandler(&wifi.bus, OnEvent, 0);
    BusSetDataHandler(&wifi.bus, OnData, 0);

    //  Without its interrupt the driver still works, polling as often as it did before it had one.

    wifi.card_interrupt = (wifi.sdio.EnableCardInterrupt(INTERRUPT_FUNCTIONS) == SDHCI_OK);

    const int32_t result = Configure(request);

    *detail = wifi.detail;

    return result;
}

static uint32_t Status(WiFiStatusReply *reply)
{
    memset(reply, 0, sizeof(*reply));

    reply->result = WIFI_SUCCESS;
    reply->chip_id = wifi.chip.id;
    reply->chip_revision = wifi.chip.revision;
    reply->bus_clock_hz = wifi.sdio.ClockHz();
    reply->bus_width = wifi.sdio.BusWidth();
    reply->core_count = wifi.chip.core_count;

    for (uint32_t i = 0; i < wifi.chip.core_count; i++)
    {
        reply->cores[i].id = wifi.chip.cores[i].id;
        reply->cores[i].revision = wifi.chip.cores[i].revision;
        reply->cores[i].base = wifi.chip.cores[i].base;
        reply->cores[i].wrapper = wifi.chip.cores[i].wrapper;
    }

    reply->ram_base = wifi.chip.ram_base;
    reply->ram_size = wifi.chip.ram_size;
    reply->firmware_state = wifi.state;
    reply->firmware_error = wifi.error;
    reply->firmware_detail = wifi.detail;
    reply->save_restore = (uint32_t)wifi.save_restore;
    memcpy(reply->mac, wifi.mac, sizeof(reply->mac));
    memcpy(reply->country, wifi.country, sizeof(reply->country));
    reply->frames_sent = wifi.bus.statistics.frames_sent;
    reply->frames_received = wifi.bus.statistics.frames_received;
    reply->events = wifi.bus.statistics.events;
    reply->bad_frames = wifi.bus.statistics.bad_frames;
    reply->credit_frames = wifi.bus.statistics.credit_frames;
    reply->supplicant = wifi.supplicant;
    reply->io_type = wifi.io_type;
    reply->scan_version = wifi.scan_version;
    reply->scans = wifi.scans;
    reply->malformed_events = wifi.malformed_events;
    reply->data_sent = wifi.bus.statistics.data_sent;
    reply->data_received = wifi.rings.statistics.received;
    reply->receive_drops = wifi.rings.statistics.receive_drops + wifi.data_dropped;
    reply->transmit_drops = wifi.transmit_drops + wifi.rings.statistics.bad_slots;
    reply->card_interrupt = (uint32_t)wifi.card_interrupt;
    reply->card_interrupts = wifi.card_interrupts;
    reply->missed_interrupts = wifi.missed_interrupts;
    reply->other_wakes = wifi.other_wakes;
    reply->miss_host_state = wifi.missed.host_state;
    reply->miss_host_flags = wifi.missed.host_flags;
    reply->miss_host_mask = wifi.missed.host_mask;
    reply->miss_host_enable = wifi.missed.host_enable;
    reply->miss_card_interrupts = wifi.missed.card_interrupts;
    reply->unprompted_failures = wifi.bus.statistics.unprompted_failures;
    memcpy(reply->bad_by_reason, wifi.bus.statistics.bad_by_reason, sizeof(reply->bad_by_reason));
    reply->last_bad_reason = wifi.bus.last_bad_reason;
    reply->last_bad_length = wifi.bus.last_bad_length;
    memcpy(reply->last_bad_frame, wifi.bus.last_bad_frame, sizeof(reply->last_bad_frame));

    if (wifi.state == WIFI_FIRMWARE_RUNNING)
    {
        ShowLink(reply);
    }

    memcpy(reply->version, wifi.version, sizeof(reply->version));
    memcpy(reply->capabilities, wifi.capabilities, sizeof(reply->capabilities));

    return sizeof(*reply);
}

static void ServeRingClient(uint32_t channel, uint64_t page, uint32_t client, uint32_t length)
{
    PacketRingAttachRequest request = {0, 0};
    PacketRingAttachReply reply = {-1};

    if (length == sizeof(request))
    {
        memcpy(&request, (const void *)(page + CHANNEL_REQUEST_OFFSET), sizeof(request));
    }

    if (request.kind == PACKET_RING_REQUEST_ATTACH)
    {
        reply.result = RingServerAttach(&wifi.server, client, request.token);

        if (reply.result == 0)
        {
            FramesRestart(&wifi.rings);
        }
    }

    memcpy((void *)(page + CHANNEL_REPLY_OFFSET), &reply, sizeof(reply));
    sc_ChannelReply(channel, sizeof(reply), 0);
}

static void Serve(uint32_t channel, uint64_t page, int length, uint64_t data_length)
{
    union
    {
        WiFiRequest request;
        WiFiLoadRequest load;
        WiFiStartRequest start;
        WiFiScanRequest scan;
        WiFiJoinRequest join;
    } message;
    WiFiResultReply result = {WIFI_BAD_REQUEST, 0};
    WiFiScanResultsReply results;
    const void *reply = &result;
    uint32_t reply_length = sizeof(result);
    uint32_t reply_data_length = 0;

    memset(&message, 0, sizeof(message));
    memcpy(&message, (const void *)(page + CHANNEL_REQUEST_OFFSET), ((uint32_t)length < sizeof(message)) ? (uint32_t)length : sizeof(message));

    switch (message.request.kind)
    {
    case WIFI_REQUEST_STATUS:
        reply_length = Status(&status_reply);
        reply = &status_reply;
        break;

    case WIFI_REQUEST_LOAD:
        if ((uint32_t)length >= sizeof(message.load))
        {
            result.result = Load(&message.load, data_length, page, &result.detail);
        }
        break;

    case WIFI_REQUEST_START:
        if ((uint32_t)length >= sizeof(message.start))
        {
            result.result = Start(&message.start, &result.detail);
        }
        break;

    case WIFI_REQUEST_SCAN:
        if ((uint32_t)length >= sizeof(message.scan))
        {
            result.result = Scan(&message.scan);
            result.detail = wifi.scans;
        }
        break;

    case WIFI_REQUEST_SCAN_RESULTS:
        reply_length = ScanResults(page, &results, &reply_data_length);
        reply = &results;
        break;

    case WIFI_REQUEST_JOIN:
        if ((uint32_t)length >= sizeof(message.join))
        {
            result.result = Join(&message.join, &result.detail);
        }

        Wipe(&message, sizeof(message));
        Wipe((void *)(page + CHANNEL_REQUEST_OFFSET), sizeof(message.join));
        break;

    case WIFI_REQUEST_LEAVE:
        result.result = Leave(&result.detail);
        break;

    default:
        break;
    }

    memcpy((void *)(page + CHANNEL_REPLY_OFFSET), reply, reply_length);
    sc_ChannelReply(channel, reply_length, reply_data_length);
}

static uint64_t NowUs(void)
{
    uint64_t ticks;
    uint64_t frequency;

    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

    return (frequency >= 1000000) ? ticks / (frequency / 1000000) : 0;
}

static void TakeInterruptSnapshot(InterruptSnapshot *snapshot)
{
    uint8_t enable = 0;
    uint8_t pending = 0;

    snapshot->host_state = wifi.sdio.Host().Read(SDHCI_STATUS);
    snapshot->host_flags = wifi.sdio.Host().Read(SDHCI_INT_FLAGS);
    snapshot->host_mask = wifi.sdio.Host().Read(SDHCI_INT_MASK);
    snapshot->host_enable = wifi.sdio.Host().Read(SDHCI_INT_ENABLE);

    wifi.sdio.Read8(0, SDIO_CCCR_INT_ENABLE, &enable);
    wifi.sdio.Read8(0, SDIO_CCCR_INT_PENDING, &pending);

    snapshot->card_interrupts = (uint32_t)enable | ((uint32_t)pending << 8);
}

extern "C" int main(const StartInformation *start)
{
    const uint64_t arg = start->argument_;

    uint32_t device;
    uint32_t channel;
    uint64_t registers;
    uint64_t page;
    uint64_t data_size;
    uint32_t poll_failures = 0;
    uint64_t last_tick_us = 0;

    if (SD_CARD_ARGUMENT_CLOCK_HZ(arg) == 0)
    {
        sc_Write("wifi driver: no controller clock rate\n");
        return 1;
    }

    if (sc_DriverTakeOver() != DRIVER_SUCCESS)
    {
        sc_Write("wifi driver: it could not take over\n");
        return 1;
    }

    if (sc_DeviceOpen(DEVICE_NAME_WIFI_SDIO, &device, &registers) != DEVICE_SUCCESS)
    {
        sc_Write("wifi driver: the SDIO controller did not open\n");
        return 1;
    }

    SdhciHost *host = SdhciHost::Create(SD_CARD_ARGUMENT_CONTROLLER(arg), device, registers, SD_CARD_ARGUMENT_CLOCK_HZ(arg));

    if (host == nullptr)
    {
        sc_Write("wifi driver: an unknown SDIO controller\n");
        return 1;
    }

    wifi.sdio.Attach(*host);

    if (BringUp(SD_CARD_ARGUMENT_HIGH_SPEED(arg)) != SDHCI_OK)
    {
        sc_Write("wifi driver: the chip did not come up\n");
        return 1;
    }

    if ((sc_ChannelOpen(CHANNEL_NAME_WIFI, &channel, &page, &data_size) != CHANNEL_SUCCESS) || (data_size < PACKET_RING_DATA_SIZE))
    {
        sc_Write("wifi driver: the wifi channel did not open\n");
        return 1;
    }

    if (sc_InterruptRoute(device, channel) != DEVICE_SUCCESS)
    {
        sc_Write("wifi driver: the SDIO interrupt could not be routed\n");
        return 1;
    }

    wifi.channel = channel;
    FramesAttach(&wifi.rings, (uint8_t *)(page + CHANNEL_DATA_OFFSET));
    RingServerOpen(&wifi.server, channel, (uint8_t *)(page + CHANNEL_DATA_OFFSET), ETHERNET_MTU);
    RingServerShow(&wifi.server);

    const WiFiReadyPost ready = {WIFI_POST_CHIP_READY, wifi.chip.id, wifi.chip.ram_size};

    sc_ChannelPost(channel, &ready, sizeof(ready));

    for (;;)
    {
        ChannelRequest from = {};
        int card_woke = 0;
        const int trusted = wifi.card_interrupt && ((wifi.missed_interrupts == 0) || (NowUs() - wifi.last_missed_us >= MISSED_POLLING_US));
        const int polling = !trusted && (wifi.link.state == WIFI_LINK_UP);
        const uint64_t wait_us = wifi.bus.more_frames     ? NEXT_PASS_US
                                 : wifi.awaiting_credit ? CREDIT_POLL_US
                                 : polling              ? LINK_UP_POLL_INTERVAL_US
                                                        : POLL_INTERVAL_US;
        const uint64_t timeout = (wifi.state == WIFI_FIRMWARE_RUNNING) ? wait_us : CHANNEL_WAIT_FOREVER;
        const int length = sc_ChannelReceiveFrom(channel, timeout, &from);

        //  The kernel power-cycles the chip before the next driver has it, so a client of the rings loses the link at once.

        if (length == CHANNEL_QUIESCE)
        {
            if (wifi.server.link_up)
            {
                RingServerSetLink(&wifi.server, wifi.mac, 0);
            }

            sc_DriverHandOver();
            continue;
        }

        //  Only the kernel may scan, join or load the firmware.

        if (length >= 0)
        {
            if (from.client == CHANNEL_KERNEL_CLIENT)
            {
                Serve(channel, page, length, from.data_length);
            }
            else
            {
                ServeRingClient(channel, page, from.client, (uint32_t)length);
            }
        }
        else if (length == CHANNEL_CLIENT_EXITED)
        {
            RingServerClientExited(&wifi.server, from.client);
        }
        else if (length == CHANNEL_EVENT)
        {
            //  A kernel signal wakes the driver too; the line still asserted says the chip did.

            card_woke = wifi.card_interrupt && ((wifi.sdio.Host().Read(SDHCI_INT_FLAGS) & INT_CARD) != 0);
            wifi.card_interrupts += card_woke ? 1 : 0;
            wifi.other_wakes += card_woke ? 0 : 1;
        }
        else if (length != CHANNEL_TIMED_OUT)
        {
            sc_Write("wifi driver: a receive failed\n");
            return 1;
        }

        //  A firmware the bus can no longer reach ends the driver; its successor starts the chip again.

        if (wifi.state == WIFI_FIRMWARE_RUNNING)
        {
            InterruptSnapshot snapshot = {0};
            const int checking = wifi.card_interrupt && (length == CHANNEL_TIMED_OUT);

            if (checking)
            {
                TakeInterruptSnapshot(&snapshot);
            }

            poll_failures = (BusPoll(&wifi.bus) == BUS_OK) ? 0 : poll_failures + 1;

            if (checking && (wifi.bus.interrupt_status != 0))
            {
                wifi.missed_interrupts++;
                wifi.last_missed_us = NowUs();
                wifi.missed = snapshot;
            }

            if (poll_failures >= MAX_POLL_FAILURES)
            {
                sc_Write("wifi driver: the chip stopped answering\n");
                return 1;
            }

            //  The poll cleared what the chip raised, so its line can fire again; the kernel masked it when it fired.  A
            //      line that keeps firing with nothing raised would spin the driver, so it goes back to polling.

            wifi.idle_interrupts = (card_woke && (wifi.bus.interrupt_status == 0)) ? wifi.idle_interrupts + 1 : 0;

            if (wifi.idle_interrupts >= MAX_IDLE_INTERRUPTS)
            {
                wifi.sdio.Host().Write(SDHCI_INT_ENABLE, 0);
                wifi.card_interrupt = 0;
                wifi.idle_interrupts = 0;
                sc_Write("wifi driver: the SDIO interrupt fires with nothing raised: polling instead\n");
            }

            if (wifi.card_interrupt)
            {
                wifi.sdio.RearmCardInterrupt();
            }

            sc_InterruptAck(device);

            Transmit();

            //  Scans and joins are timed in ticks, however often requests and frames wake the loop.

            const uint64_t now_us = NowUs();
            const int tick = (now_us - last_tick_us >= POLL_INTERVAL_US);

            last_tick_us = tick ? now_us : last_tick_us;

            if (tick && (wifi.scan_outcome == WIFI_SCAN_RUNNING) && (++wifi.scan_polls >= SCAN_POLL_LIMIT))
            {
                FinishScan(WIFI_SCAN_TIMED_OUT, 0);
            }

            if (wifi.scan_done)
            {
                const WiFiScanDonePost done = {WIFI_POST_SCAN_DONE, wifi.scans, wifi.scan_outcome, scan_table.count};

                wifi.scan_done = 0;
                sc_ChannelPost(channel, &done, sizeof(done));
            }

            if (tick)
            {
                LinkPoll(&wifi.link);
            }

            //  A failed join can leave the firmware still trying, or associated without keys.

            if (wifi.link.abandon)
            {
                wifi.link.abandon = 0;
                Disassociate();
            }

            //  The interface's link first, so whatever the link post sets off finds it up.

            RingServerSetLink(&wifi.server, wifi.mac, (wifi.link.state == WIFI_LINK_UP) ? 1 : 0);

            if (wifi.link.changed)
            {
                WiFiLinkPost post;

                memset(&post, 0, sizeof(post));
                post.kind = WIFI_POST_LINK;
                post.join = wifi.link.join;
                post.state = wifi.link.state;
                post.cause = wifi.link.cause;
                post.event = wifi.link.event;
                post.event_status = wifi.link.event_status;
                post.event_reason = wifi.link.event_reason;

                if (wifi.link.state == WIFI_LINK_UP)
                {
                    memcpy(post.bssid, wifi.link.bssid, sizeof(post.bssid));
                }

                wifi.link.changed = 0;
                sc_ChannelPost(channel, &post, sizeof(post));
            }

            if (wifi.rings.received > 0)
            {
                wifi.rings.received = 0;
                RingServerReceived(&wifi.server);
            }
        }
    }
}
