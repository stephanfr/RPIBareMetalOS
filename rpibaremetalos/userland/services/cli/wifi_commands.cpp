// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <format>
#include <inplace_vector>
#include <string.h>

#include <minimaltcpip.h>
#include <secret_bytes.h>

#include "commands.h"
#include "devices/wifi_join.h"
#include "devices/wifi_scan.h"
#include "events.h"
#include "inspect.h"
#include "management.h"
#include "program_control.h"
#include "wifi.h"

//  The kernel's WiFi task loads the firmware, joins and rejoins, and keeps the passphrase.  These ask it to, and show how it went.

namespace
{
    using cli::CommandParser;
    using minimaltcpip::mac_address;
    using minstd::string_view;

    constexpr uint64_t START_POLL_US = 50000;
    constexpr uint32_t START_POLLS = 200;   //  10 s: SDIO bring-up through EL2 is slow
    constexpr uint32_t LOAD_POLLS = 1200;   //  60 s: 600 KB written and read back through EL2, then the start
    constexpr size_t CAPABILITIES_PER_LINE = 72;

    bool Matches(const char *token, const char *word)
    {
        return (token != nullptr) && (strncmp(token, word, 16) == 0);
    }

    minstd::string_view CoreName(uint32_t id)
    {
        switch (id)
        {
        case 0x800:
            return "chipcommon";
        case 0x80E:
            return "internal memory";
        case 0x812:
            return "802.11 MAC";
        case 0x827:
            return "PMU";
        case 0x829:
            return "SDIO device";
        case 0x82A:
            return "ARM Cortex-M3";
        case 0x83E:
            return "ARM Cortex-R4";
        case 0x840:
            return "GCI";
        case 0x849:
            return "system memory";
        default:
            return "";
        }
    }

    //  Has a scan, a join or a leave done, and waits for its end.  Null if it wasn't, which it says.  Wipes the request, which may hold a
    //      passphrase.

    minstd::unique_ptr<WiFiResult> Carry(Session &session, ManagementWiFi &request)
    {
        const int started = sc_Manage(MANAGEMENT_WIFI, &request, sizeof(request));

        minimalcrypto::wipe(request);

        if (started != MANAGEMENT_SUCCESS)
        {
            session << minstd::string_view((started == MANAGEMENT_BUSY) ? "wifi: an earlier scan, join or leave hasn't ended yet\n" : "wifi: the kernel refused\n");
            return minstd::unique_ptr<WiFiResult>();
        }

        for (;;)
        {
            const auto wifi = InspectOne<WiFiInformation>(INSPECT_WIFI);

            if (!wifi || (wifi->busy_ == 0))
            {
                break;
            }

            AwaitEvent(CHANNEL_WAIT_FOREVER);
        }

        auto result = InspectOne<WiFiResult>(INSPECT_WIFI_RESULT);

        if (!result)
        {
            session << "wifi: the kernel did not say how it went\n";
        }

        return result;
    }

    bool FirmwareRunning(Session &session, const WiFiInformation &wifi)
    {
        const bool running = (wifi.served_ != 0) && (wifi.load_state_ == WIFI_LOAD_RUNNING);

        if (!running)
        {
            session << "wifi: the firmware isn't running (wifi start)\n";
        }

        return running;
    }

    void ShowDriver(Session &session, const WiFiInformation &wifi)
    {
        line_buffer line;

        session << minstd::format(line, "wifi: pins {}\n", TextOf(wifi.pins_));

        if (const minstd::optional<ProgramInformation> driver = InspectProgram("wifi"))
        {
            session << minstd::format(line, "wifi: driver {}, process {}, {} start(s), {} exit(s)\n", TextOf(driver->state_), driver->process_id_, driver->starts_,
                                      driver->exits_);
        }
    }

    void ShowLoad(Session &session, const WiFiInformation &wifi)
    {
        line_buffer line;

        switch (wifi.load_state_)
        {
        case WIFI_LOAD_RUNNING:
            session << minstd::format(line, "wifi: firmware running, loaded in {} ms{}\n", wifi.load_ms_, (wifi.clm_loaded_ != 0) ? "" : ", without its CLM blob");
            break;

        case WIFI_LOAD_NO_FIRMWARE:
            session << minstd::format(line, "wifi: {} is {}: put the firmware on the boot partition (make wifi-firmware)\n", TextOf(wifi.load_file_),
                                      TextOf(wifi.load_problem_));
            break;

        case WIFI_LOAD_FAILED:
            session << minstd::format(line, "wifi: firmware failed: {}: {} (result {}, detail {})\n", TextOf(wifi.load_file_), TextOf(wifi.load_problem_),
                                      wifi.load_error_, wifi.load_detail_);
            break;

        default:
            session << minstd::format(line, "wifi: firmware {}\n", (wifi.load_state_ == WIFI_LOAD_LOADING) ? "loading" : "not loaded");
            break;
        }
    }

    //  Two letters, upper-cased; an empty country is the firmware's default.

    bool ParseCountry(const char *token, char country[WIFI_COUNTRY_LENGTH])
    {
        memset(country, 0, WIFI_COUNTRY_LENGTH);

        if (token == nullptr)
        {
            return true;
        }

        for (size_t i = 0; i < 2; i++)
        {
            const char c = ((token[i] >= 'a') && (token[i] <= 'z')) ? static_cast<char>(token[i] - 'a' + 'A') : token[i];

            if ((c < 'A') || (c > 'Z'))
            {
                return false;
            }

            country[i] = c;
        }

        return token[2] == '\0';
    }

    void Start(CommandParser &parser, Session &session, const WiFiInformation &before)
    {
        ManagementWiFi request = {.action_ = WIFI_ACTION_START};

        if (!ParseCountry(parser.NextToken(), request.country_))
        {
            session << "Usage: wifi start [COUNTRY], COUNTRY two letters (ISO 3166)\n";
            return;
        }

        if (sc_Manage(MANAGEMENT_WIFI, &request, sizeof(request)) != MANAGEMENT_SUCCESS)
        {
            session << "wifi: the kernel refused\n";
            return;
        }

        auto wifi = InspectOne<WiFiInformation>(INSPECT_WIFI);

        for (uint32_t poll = 0; wifi && (poll < START_POLLS) && (wifi->served_ == 0); poll++)
        {
            Pause(START_POLL_US);
            wifi = InspectOne<WiFiInformation>(INSPECT_WIFI);
        }

        if (!wifi || (wifi->served_ == 0))
        {
            session << "wifi: the chip did not answer\n";
            ShowDriver(session, wifi ? *wifi : before);
            return;
        }

        session << "wifi: the chip answered; loading the firmware\n";

        for (uint32_t poll = 0; wifi && (poll < LOAD_POLLS) && ((wifi->loads_ == before.loads_) || (wifi->load_state_ == WIFI_LOAD_LOADING)); poll++)
        {
            Pause(START_POLL_US);
            wifi = InspectOne<WiFiInformation>(INSPECT_WIFI);
        }

        if (wifi)
        {
            ShowLoad(session, *wifi);
        }
    }

    void Stop(Session &session)
    {
        const ManagementWiFi request = {.action_ = WIFI_ACTION_STOP};

        session << minstd::string_view((sc_Manage(MANAGEMENT_WIFI, &request, sizeof(request)) == MANAGEMENT_SUCCESS) ? "wifi: stopping the driver\n" : "wifi: the kernel refused\n");
    }

    minstd::string_view BandName(uint8_t band)
    {
        return minstd::string_view((band == WIFI_BAND_2G) ? "2.4 GHz" : (band == WIFI_BAND_5G) ? "5 GHz" : "band unknown");
    }

    void ShowLink(Session &session, const WiFiInformation &wifi, const WiFiStatusReply &reply)
    {
        line_buffer line;
        char name[WIFI_SSID_LENGTH + 1];
        const string_view wanted = TextOf(wifi.wanted_ssid_);

        PrintableSsid(reply.ssid, reply.ssid_length, name);

        if (reply.link_state == WIFI_LINK_UP)
        {
            session << minstd::format(line, "wifi: link up on '{}', BSSID {}, channel {}, {}, RSSI {} dBm\n", name,
                                      mac_address(reply.bssid).to_string(), reply.channel, BandName(reply.band), reply.rssi);
        }
        else if (reply.link_state == WIFI_LINK_JOINING)
        {
            session << minstd::format(line, "wifi: joining '{}'\n", name);
        }
        else
        {
            session << minstd::format(line, "wifi: link down{}{}{}: {}\n", (reply.ssid_length != 0) ? " on '" : "", name,
                                      (reply.ssid_length != 0) ? "'" : "", WiFiLinkCauseName(reply.link_cause));
        }

        session << minstd::format(line, "wifi: {} join(s), {} up, {} lost; supplicant status {}, reason {}\n", reply.joins, reply.link_ups,
                                  reply.link_losses, reply.supplicant_status, reply.supplicant_reason);

        if (wifi.wanted_ == 0)
        {
            return;
        }

        if (wifi.retry_in_ms_ > 0)
        {
            session << minstd::format(line, "wifi: joining '{}' again in {} s, after {} failure(s)\n", wanted, (wifi.retry_in_ms_ + 999) / 1000,
                                      wifi.failures_);
        }
        else
        {
            session << minstd::format(line, "wifi: '{}' is joined again whenever the link is lost (wifi leave forgets it)\n", wanted);
        }

        if (wifi.wanted_band_ != 0)
        {
            session << minstd::format(line, "wifi: its joins take {} only\n", BandName(static_cast<uint8_t>(wifi.wanted_band_)));
        }
        else if (wifi.preferred_band_ != 0)
        {
            session << minstd::format(line, "wifi: its joins prefer {}\n", BandName(static_cast<uint8_t>(wifi.preferred_band_)));
        }
    }

    void ShowFirmware(Session &session, const WiFiInformation &wifi, WiFiStatusReply &reply)
    {
        line_buffer line;

        ShowLoad(session, wifi);

        if (reply.firmware_state != WIFI_FIRMWARE_RUNNING)
        {
            if (reply.firmware_state == WIFI_FIRMWARE_FAILED)
            {
                session << minstd::format(line, "wifi: the driver's firmware failed: result {}, detail {}\n", reply.firmware_error,
                                          reply.firmware_detail);
            }

            return;
        }

        for (char *at = reply.version; *at != '\0'; at++)
        {
            *at = (*at == '\n') ? ' ' : *at;
        }

        session << minstd::format(line, "wifi: firmware {}\n", reply.version);
        session << minstd::format(line, "wifi: MAC {}, country {}, save/restore {}\n", mac_address(reply.mac).to_string(),
                                  (reply.country[0] != '\0') ? reply.country : "the firmware's default", reply.save_restore ? "on" : "off");
        if (reply.supplicant > 0)
        {
            session << "wifi: firmware supplicant present (it answers sup_wpa)\n";
        }
        else if (reply.supplicant < 0)
        {
            session << minstd::format(line, "wifi: firmware supplicant absent (sup_wpa refused, error {})\n", reply.supplicant);
        }
        else
        {
            session << "wifi: firmware supplicant unknown (sup_wpa unanswered)\n";
        }
        session << minstd::format(line, "wifi: frames {} sent, {} received, {} events, {} credit only, {} bad\n", reply.frames_sent,
                                  reply.frames_received, reply.events, reply.credit_frames, reply.bad_frames);
        session << minstd::format(line, "wifi: Ethernet {} sent, {} received; dropped {} sending, {} receiving\n", reply.data_sent,
                                  reply.data_received, reply.transmit_drops, reply.receive_drops);
        if (reply.bad_frames != 0)
        {
            session << minstd::format(line, "wifi: bad frames: {} header, {} offset, {} data header, {} channel, {} length, {} superframe; "
                                      "{} failed read(s) no frame was announced for\n",
                                      reply.bad_by_reason[WIFI_BAD_HEADER], reply.bad_by_reason[WIFI_BAD_OFFSET],
                                      reply.bad_by_reason[WIFI_BAD_DATA_HEADER], reply.bad_by_reason[WIFI_BAD_CHANNEL],
                                      reply.bad_by_reason[WIFI_BAD_LENGTH], reply.bad_by_reason[WIFI_BAD_SUPERFRAME],
                                      reply.unprompted_failures);

            static const char *const REASONS[WIFI_BAD_REASONS] = {"header", "offset", "data header", "channel", "length", "superframe"};
            const uint32_t shown = (reply.last_bad_length < WIFI_BAD_FRAME_KEPT) ? reply.last_bad_length : WIFI_BAD_FRAME_KEPT;

            session << minstd::format(line, "  the last, bad {}, {} bytes:", (reply.last_bad_reason < WIFI_BAD_REASONS) ? REASONS[reply.last_bad_reason] : "?",
                                      reply.last_bad_length);

            for (uint32_t i = 0; i < shown; i++)
            {
                session << minstd::format(line, "{}{:02x}", ((i % 16) == 0) ? "\n   " : " ", static_cast<uint32_t>(reply.last_bad_frame[i]));
            }

            session << "\n";
        }

        if (reply.card_interrupt != 0)
        {
            session << minstd::format(line, "wifi: woken by the chip's interrupt {} time(s), otherwise {}; {} missed, found by a poll\n",
                                      reply.card_interrupts, reply.other_wakes, reply.missed_interrupts);

            if (reply.missed_interrupts != 0)
            {
                session << minstd::format(line,
                                          "wifi: at the last miss: SDHCI state {:08x} (DAT1 {}), status {:08x}, status enable {:08x}, "
                                          "signal enable {:08x}; CCCR enable {:02x}, pending {:02x}\n",
                                          reply.miss_host_state, (reply.miss_host_state >> 21) & 1, reply.miss_host_flags,
                                          reply.miss_host_mask, reply.miss_host_enable, reply.miss_card_interrupts & 0xFF,
                                          (reply.miss_card_interrupts >> 8) & 0xFF);
            }
        }
        else
        {
            session << "wifi: polling the chip: its interrupt couldn't be enabled\n";
        }

        session << minstd::format(line, "wifi: io type {}, scan version {}{}, {} scan(s), {} malformed event(s)\n", reply.io_type,
                                  reply.scan_version, (reply.scan_version == 0) ? "" : " (the driver can't scan with it)", reply.scans,
                                  reply.malformed_events);

        ShowLink(session, wifi, reply);

        //  The capabilities, wrapped at a word.

        const char *rest = reply.capabilities;

        while (*rest != '\0')
        {
            size_t length = strnlen(rest, CAPABILITIES_PER_LINE);

            if (rest[length] != '\0')
            {
                while ((length > 0) && (rest[length] != ' '))
                {
                    length--;
                }

                length = (length == 0) ? CAPABILITIES_PER_LINE : length;
            }

            minstd::fixed_string<CAPABILITIES_PER_LINE + 1> words;

            for (size_t i = 0; i < length; i++)
            {
                words.push_back(rest[i]);
            }

            session << minstd::format(line, "  cap: {}\n", words.c_str());

            rest += length;

            while (*rest == ' ')
            {
                rest++;
            }
        }
    }

    void Status(Session &session, const WiFiInformation &wifi)
    {
        line_buffer line;

        if (wifi.served_ == 0)
        {
            ShowDriver(session, wifi);
            return;
        }

        auto status = InspectOne<WiFiStatusReply>(INSPECT_WIFI_DRIVER);

        if (!status)
        {
            session << "wifi: the driver did not give its status\n";
            return;
        }

        WiFiStatusReply &reply = *status;

        session << minstd::format(line, "wifi: pins {}\n", TextOf(wifi.pins_));
        session << minstd::format(line, "wifi: chip {:x} revision {}, SDIO {} bit at {} kHz, {} cores, {} KB RAM at {:#x}\n", reply.chip_id,
                                  reply.chip_revision, reply.bus_width, reply.bus_clock_hz / 1000, reply.core_count, reply.ram_size / 1024,
                                  reply.ram_base);

        for (uint32_t i = 0; i < reply.core_count; i++)
        {
            const WiFiCore &core = reply.cores[i];

            session << minstd::format(line, "  core {:#05x} rev {:>2}  base {:#010x}  wrapper {:#010x}  {}\n", core.id, core.revision,
                                      core.base, core.wrapper, CoreName(core.id));
        }

        ShowFirmware(session, wifi, reply);
    }

    minstd::string_view ScanOutcome(uint32_t outcome)
    {
        switch (outcome)
        {
        case WIFI_SCAN_COMPLETE:
            return "";
        case WIFI_SCAN_RUNNING:
            return ", still running: these are what had come in";
        case WIFI_SCAN_FAILED:
            return ", ended early by the firmware";
        case WIFI_SCAN_TIMED_OUT:
            return ", never finished by the firmware: these are what had come in";
        default:
            return ", with no scan run";
        }
    }

    void Scan(CommandParser &parser, Session &session, const WiFiInformation &wifi)
    {
        line_buffer line;
        const char *ssid = parser.NextToken();
        const size_t ssid_length = (ssid != nullptr) ? strnlen(ssid, WIFI_SSID_LENGTH + 1) : 0;

        if ((ssid_length > WIFI_SSID_LENGTH) || (parser.NextToken() != nullptr))
        {
            session << "Usage: wifi scan [SSID], SSID up to 32 characters, quoted if it has spaces\n";
            return;
        }

        if (!FirmwareRunning(session, wifi))
        {
            return;
        }

        session << "wifi: scanning\n";

        ManagementWiFi request = {.action_ = WIFI_ACTION_SCAN, .ssid_length_ = static_cast<uint32_t>(ssid_length)};

        memcpy(request.ssid_, ssid, ssid_length);

        const auto result = Carry(session, request);

        if (!result)
        {
            return;
        }

        if (result->done_ == 0)
        {
            session << minstd::format(line, "wifi: no scan: {} ({})\n", TextOf(result->problem_), result->error_);
            return;
        }

        minstd::inplace_vector<WiFiScanEntry, WIFI_MAX_SCAN_ENTRIES> networks;

        InspectEach<WiFiScanEntry>(INSPECT_WIFI_NETWORKS, [&networks](const WiFiScanEntry &entry)
        {
            if (networks.size() < networks.capacity())
            {
                networks.push_back(entry);
            }
        });

        session << minstd::format(line, "wifi: {} network(s) in {} ms from {} report(s){}\n", networks.size(), result->elapsed_ms_, result->scan_reports_,
                                  ScanOutcome(result->scan_outcome_));

        if (result->scan_outcome_ == WIFI_SCAN_FAILED)
        {
            session << minstd::format(line, "wifi: the firmware's status {}\n", result->scan_status_);
        }

        if (result->scan_dropped_ > 0)
        {
            session << minstd::format(line, "wifi: {} report(s) malformed or beyond the {} kept\n", result->scan_dropped_, WIFI_MAX_SCAN_ENTRIES);
        }

        if (networks.empty())
        {
            return;
        }

        session << minstd::format(line, "  {:<32}  {:<17}  {:>4}  {:>3}  {:>5}  {:>4}  {}\n", "SSID", "BSSID", "Band", "Ch", "Width", "RSSI", "Security");

        for (const WiFiScanEntry &entry : networks)
        {
            char name[WIFI_SSID_LENGTH + 1];

            PrintableSsid(entry, name);

            session << minstd::format(line, "  {:<32}  {:<17}  {:>4}  {:>3}  {:>5}  {:>4}  {}\n", (entry.ssid_length == 0) ? "(hidden)" : name,
                                      mac_address(entry.bssid).to_string(),
                                      (entry.band == WIFI_BAND_2G)   ? "2.4"
                                      : (entry.band == WIFI_BAND_5G) ? "5"
                                                                     : "?",
                                      entry.channel, entry.bandwidth_mhz, entry.rssi, WiFiSecurityName(entry.security));
        }
    }

    //  "band" can't be a passphrase, which has at least 8 characters.

    void Join(CommandParser &parser, Session &session, const WiFiInformation &wifi)
    {
        line_buffer line;
        const char *ssid = parser.NextToken();
        const size_t ssid_length = (ssid != nullptr) ? strnlen(ssid, WIFI_SSID_LENGTH + 1) : 0;
        const char *rest[4] = {parser.NextToken(), parser.NextToken(), parser.NextToken(), parser.NextToken()};
        const uint32_t after_passphrase = Matches(rest[0], "band") ? 0 : 1;
        const char *passphrase = (after_passphrase == 1) ? rest[0] : nullptr;
        const size_t passphrase_length = (passphrase != nullptr) ? strnlen(passphrase, WIFI_PASSPHRASE_LENGTH + 1) : 0;
        const char *band_keyword = rest[after_passphrase];
        const char *band_name = rest[after_passphrase + 1];
        uint32_t band = 0;

        const bool band_ok = (band_keyword == nullptr) ||
                             (Matches(band_keyword, "band") && (band_name != nullptr) && ParseWiFiBand(band_name, strnlen(band_name, 8), band) &&
                              (band != 0) && (rest[after_passphrase + 2] == nullptr));

        if ((ssid_length == 0) || (ssid_length > WIFI_SSID_LENGTH) || !band_ok || (parser.NextToken() != nullptr) ||
            ((passphrase != nullptr) && !ValidWiFiPassphrase(passphrase, passphrase_length)))
        {
            session << "Usage: wifi join SSID [PASSPHRASE] [band 2.4|5], SSID up to 32 characters, PASSPHRASE 8-63 characters or 64\n"
                       "       hex digits, either quoted if it has spaces; a band named is the only one this network's joins use\n";
            return;
        }

        if (!FirmwareRunning(session, wifi))
        {
            return;
        }

        char name[WIFI_SSID_LENGTH + 1];

        PrintableSsid(ssid, ssid_length, name);
        session << minstd::format(line, "wifi: looking for '{}'\n", name);

        ManagementWiFi request = {.action_ = WIFI_ACTION_JOIN,
                                  .band_ = band,
                                  .ssid_length_ = static_cast<uint32_t>(ssid_length),
                                  .passphrase_length_ = static_cast<uint32_t>(passphrase_length)};

        memcpy(request.ssid_, ssid, ssid_length);
        memcpy(request.passphrase_, passphrase, passphrase_length);

        const auto result = Carry(session, request);

        if (!result)
        {
            return;
        }

        if (result->done_ != 0)
        {
            session << minstd::format(line, "wifi: joined '{}' in {} ms: BSSID {}, channel {}, {}, {}\n", name, result->elapsed_ms_,
                                      mac_address(result->link_.bssid).to_string(), result->network_.channel, BandName(result->network_.band),
                                      WiFiSecurityName(result->network_.security));
            return;
        }

        session << minstd::format(line, "wifi: '{}' not joined: {} (error {}, detail {}; event {}, status {}, reason {}) after {} ms\n", name,
                                  TextOf(result->problem_), result->error_, result->detail_, result->link_.event, result->link_.event_status,
                                  result->link_.event_reason, result->elapsed_ms_);
    }

    void Band(CommandParser &parser, Session &session, const WiFiInformation &wifi)
    {
        line_buffer line;
        const char *name = parser.NextToken();
        uint32_t band = wifi.preferred_band_;

        if ((name != nullptr) && (!ParseWiFiBand(name, strnlen(name, 8), band) || (parser.NextToken() != nullptr)))
        {
            session << "Usage: wifi band [2.4|5|any]: the band joins prefer when they don't name one\n";
            return;
        }

        if (name != nullptr)
        {
            const ManagementWiFi request = {.action_ = WIFI_ACTION_PREFER_BAND, .band_ = band};

            if (sc_Manage(MANAGEMENT_WIFI, &request, sizeof(request)) != MANAGEMENT_SUCCESS)
            {
                session << "wifi: the kernel refused\n";
                return;
            }
        }

        session << minstd::format(line, "wifi: joins that name no band prefer {}\n", (band != 0) ? BandName(static_cast<uint8_t>(band)) : "none");
    }

    void Leave(Session &session)
    {
        ManagementWiFi request = {.action_ = WIFI_ACTION_LEAVE};

        if (const auto result = Carry(session, request))
        {
            session << minstd::string_view((result->done_ != 0) ? "wifi: left the network\n" : "wifi: the network is forgotten; the driver wasn't running to tell\n");
        }
    }
} // namespace

void WiFi(CommandParser &parser, Session &session)
{
    const char *token = parser.NextToken();

    const auto wifi = InspectOne<WiFiInformation>(INSPECT_WIFI);

    if (!wifi)
    {
        session << "wifi: no WiFi chip here\n";
        return;
    }

    if (Matches(token, "start"))
    {
        Start(parser, session, *wifi);
    }
    else if (Matches(token, "stop"))
    {
        Stop(session);
    }
    else if (Matches(token, "status"))
    {
        Status(session, *wifi);
    }
    else if (Matches(token, "scan"))
    {
        Scan(parser, session, *wifi);
    }
    else if (Matches(token, "join"))
    {
        Join(parser, session, *wifi);
    }
    else if (Matches(token, "leave"))
    {
        Leave(session);
    }
    else if (Matches(token, "band"))
    {
        Band(parser, session, *wifi);
    }
    else
    {
        session << "Usage: wifi start [COUNTRY] | stop | status | scan [SSID] | join SSID [PASSPHRASE] [band 2.4|5] | leave |\n"
                   "       band [2.4|5|any]\n";
    }
}
