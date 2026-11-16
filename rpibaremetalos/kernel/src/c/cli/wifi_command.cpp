// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/wifi_command.h"

#include <format>
#include <string.h>

#include "devices/wifi_chip.h"
#include "devices/wifi_join.h"
#include "devices/wifi_proxy.h"
#include "devices/wifi_scan.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/task_impl.h"
#include "task/tasks.h"
#include "uapi/wifi.h"
#include "utility/mac_address.h"

namespace cli::commands
{
    const CLIWiFiCommand CLIWiFiCommand::instance;

    namespace
    {
        using minstd::chrono::milliseconds;

        constexpr milliseconds CALL_TIMEOUT(2000);
        constexpr milliseconds START_POLL(50);
        constexpr uint32_t START_POLLS = 200;   //  10 s: SDIO bring-up through EL2 is slow
        constexpr uint32_t LOAD_POLLS = 1200;   //  60 s: 600 KB written and read back through EL2, then the start
        constexpr size_t CAPABILITIES_PER_LINE = 72;

        bool Matches(const char *token, const char *word)
        {
            return (token != nullptr) && (strncmp(token, word, 16) == 0);
        }

        const char *CoreName(uint32_t id)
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

        bool Served()
        {
            const DriverStatus status = GetDriverStatus(DriverId::WIFI);

            return (status.state == DriverState::RUNNING) && (status.process_id != 0) &&
                   (GetChannel(ChannelId::WIFI).Server() == status.process_id);
        }

        void ShowDriver(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const DriverStatus status = GetDriverStatus(DriverId::WIFI);

            context << minstd::format(buffer, "wifi: pins {}\n", WiFiPinout());
            context << minstd::format(buffer, "wifi: driver {}, process {}, {} start(s), {} exit(s)\n",
                                      (status.state == DriverState::RUNNING)           ? "running"
                                      : (status.state == DriverState::RESTART_PENDING) ? "restarting"
                                                                                       : "stopped",
                                      status.process_id, status.starts, status.exits);
        }

        void ShowLoad(CLISessionContext &context, const WiFiLoadStatus &load)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;

            switch (load.state)
            {
            case WiFiLoadState::RUNNING:
                context << minstd::format(buffer, "wifi: firmware running, loaded in {} ms{}\n", load.load_ms,
                                          load.clm_loaded ? "" : ", without its CLM blob");
                break;

            case WiFiLoadState::NO_FIRMWARE:
                context << minstd::format(buffer, "wifi: {} is {}: put the firmware on the boot partition (make wifi-firmware)\n",
                                          load.file, load.problem);
                break;

            case WiFiLoadState::FAILED:
                context << minstd::format(buffer, "wifi: firmware failed: {}: {} (result {}, detail {})\n", (load.file != nullptr) ? load.file : "",
                                          (load.problem != nullptr) ? load.problem : "", load.error, load.detail);
                break;

            default:
                context << minstd::format(buffer, "wifi: firmware {}\n", ToString(load.state));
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

        void Start(CommandParser &parser, CLISessionContext &context)
        {
            char country[WIFI_COUNTRY_LENGTH];

            if (!ParseCountry(parser.NextToken(), country))
            {
                context << "Usage: wifi start [COUNTRY], COUNTRY two letters (ISO 3166)\n";
                return;
            }

            const uint32_t loads = GetWiFiLoadStatus().loads;

            SetWiFiCountry(country);
            StartDriver(DriverId::WIFI);

            for (uint32_t poll = 0; (poll < START_POLLS) && !Served(); poll++)
            {
                task::Task::GetTask().SleepFor(START_POLL);
            }

            if (!Served())
            {
                context << "wifi: the chip did not answer\n";
                ShowDriver(context);
                return;
            }

            context << "wifi: the chip answered; loading the firmware\n";

            WiFiLoadStatus load = GetWiFiLoadStatus();

            for (uint32_t poll = 0; (poll < LOAD_POLLS) && ((load.loads == loads) || (load.state == WiFiLoadState::LOADING)); poll++)
            {
                task::Task::GetTask().SleepFor(START_POLL);
                load = GetWiFiLoadStatus();
            }

            ShowLoad(context, load);
        }

        const char *BandName(uint8_t band)
        {
            return (band == WIFI_BAND_2G) ? "2.4 GHz" : (band == WIFI_BAND_5G) ? "5 GHz" : "band unknown";
        }

        void ShowLink(CLISessionContext &context, const WiFiStatusReply &reply)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            char name[WIFI_SSID_LENGTH + 1];
            const WiFiLinkStatus link = GetWiFiLinkStatus();

            PrintableSsid(reply.ssid, reply.ssid_length, name);

            if (reply.link_state == WIFI_LINK_UP)
            {
                MACAddress::ToStringBuffer bssid;

                context << minstd::format(buffer, "wifi: link up on '{}', BSSID {}, channel {}, {}, RSSI {} dBm\n", name,
                                          MACAddress(reply.bssid).ToString(bssid), reply.channel, BandName(reply.band), reply.rssi);
            }
            else if (reply.link_state == WIFI_LINK_JOINING)
            {
                context << minstd::format(buffer, "wifi: joining '{}'\n", name);
            }
            else
            {
                context << minstd::format(buffer, "wifi: link down{}{}{}: {}\n", (reply.ssid_length != 0) ? " on '" : "", name,
                                          (reply.ssid_length != 0) ? "'" : "", WiFiLinkCauseName(reply.link_cause));
            }

            context << minstd::format(buffer, "wifi: {} join(s), {} up, {} lost; supplicant status {}, reason {}\n", reply.joins, reply.link_ups,
                                      reply.link_losses, reply.supplicant_status, reply.supplicant_reason);

            if (!link.wanted)
            {
                return;
            }

            if (link.retry_in_ms > 0)
            {
                context << minstd::format(buffer, "wifi: joining '{}' again in {} s, after {} failure(s)\n", link.ssid, (link.retry_in_ms + 999) / 1000,
                                          link.failures);
            }
            else
            {
                context << minstd::format(buffer, "wifi: '{}' is joined again whenever the link is lost (wifi leave forgets it)\n", link.ssid);
            }

            if (link.band != 0)
            {
                context << minstd::format(buffer, "wifi: its joins take {} only\n", BandName(static_cast<uint8_t>(link.band)));
            }
            else if (link.preferred_band != 0)
            {
                context << minstd::format(buffer, "wifi: its joins prefer {}\n", BandName(static_cast<uint8_t>(link.preferred_band)));
            }
        }

        void ShowFirmware(CLISessionContext &context, WiFiStatusReply &reply)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            MACAddress::ToStringBuffer mac;

            ShowLoad(context, GetWiFiLoadStatus());

            if (reply.firmware_state != WIFI_FIRMWARE_RUNNING)
            {
                if (reply.firmware_state == WIFI_FIRMWARE_FAILED)
                {
                    context << minstd::format(buffer, "wifi: the driver's firmware failed: result {}, detail {}\n", reply.firmware_error,
                                              reply.firmware_detail);
                }

                return;
            }

            reply.version[WIFI_VERSION_LENGTH - 1] = '\0';
            reply.capabilities[WIFI_CAPABILITIES_LENGTH - 1] = '\0';

            for (char *at = reply.version; *at != '\0'; at++)
            {
                *at = (*at == '\n') ? ' ' : *at;
            }

            context << minstd::format(buffer, "wifi: firmware {}\n", reply.version);
            context << minstd::format(buffer, "wifi: MAC {}, country {}, save/restore {}\n", MACAddress(reply.mac).ToString(mac),
                                      (reply.country[0] != '\0') ? reply.country : "the firmware's default", reply.save_restore ? "on" : "off");
            if (reply.supplicant > 0)
            {
                context << "wifi: firmware supplicant present (it answers sup_wpa)\n";
            }
            else if (reply.supplicant < 0)
            {
                context << minstd::format(buffer, "wifi: firmware supplicant absent (sup_wpa refused, error {})\n", reply.supplicant);
            }
            else
            {
                context << "wifi: firmware supplicant unknown (sup_wpa unanswered)\n";
            }
            context << minstd::format(buffer, "wifi: frames {} sent, {} received, {} events, {} credit only, {} bad\n", reply.frames_sent,
                                      reply.frames_received, reply.events, reply.credit_frames, reply.bad_frames);
            context << minstd::format(buffer, "wifi: Ethernet {} sent, {} received; dropped {} sending, {} receiving\n", reply.data_sent,
                                      reply.data_received, reply.transmit_drops, reply.receive_drops);
            if (reply.bad_frames != 0)
            {
                context << minstd::format(buffer, "wifi: bad frames: {} header, {} offset, {} data header, {} channel, {} length, {} superframe; "
                                          "{} failed read(s) no frame was announced for\n",
                                          reply.bad_by_reason[WIFI_BAD_HEADER], reply.bad_by_reason[WIFI_BAD_OFFSET],
                                          reply.bad_by_reason[WIFI_BAD_DATA_HEADER], reply.bad_by_reason[WIFI_BAD_CHANNEL],
                                          reply.bad_by_reason[WIFI_BAD_LENGTH], reply.bad_by_reason[WIFI_BAD_SUPERFRAME],
                                          reply.unprompted_failures);

                static const char *const REASONS[WIFI_BAD_REASONS] = {"header", "offset", "data header", "channel", "length", "superframe"};
                const uint32_t shown = (reply.last_bad_length < WIFI_BAD_FRAME_KEPT) ? reply.last_bad_length : WIFI_BAD_FRAME_KEPT;

                context << minstd::format(buffer, "  the last, bad {}, {} bytes:", (reply.last_bad_reason < WIFI_BAD_REASONS) ? REASONS[reply.last_bad_reason] : "?",
                                          reply.last_bad_length);

                for (uint32_t i = 0; i < shown; i++)
                {
                    context << minstd::format(buffer, "{}{:02x}", ((i % 16) == 0) ? "\n   " : " ", static_cast<uint32_t>(reply.last_bad_frame[i]));
                }

                context << "\n";
            }

            if (reply.card_interrupt != 0)
            {
                context << minstd::format(buffer, "wifi: woken by the chip's interrupt {} time(s), otherwise {}; {} missed, found by a poll\n",
                                          reply.card_interrupts, reply.other_wakes, reply.missed_interrupts);

                if (reply.missed_interrupts != 0)
                {
                    context << minstd::format(buffer,
                                              "wifi: at the last miss: SDHCI state {:08x} (DAT1 {}), status {:08x}, status enable {:08x}, "
                                              "signal enable {:08x}; CCCR enable {:02x}, pending {:02x}\n",
                                              reply.miss_host_state, (reply.miss_host_state >> 21) & 1, reply.miss_host_flags,
                                              reply.miss_host_mask, reply.miss_host_enable, reply.miss_card_interrupts & 0xFF,
                                              (reply.miss_card_interrupts >> 8) & 0xFF);
                }
            }
            else
            {
                context << "wifi: polling the chip: its interrupt couldn't be enabled\n";
            }

            context << minstd::format(buffer, "wifi: io type {}, scan version {}{}, {} scan(s), {} malformed event(s)\n", reply.io_type,
                                      reply.scan_version, (reply.scan_version == 0) ? "" : " (the driver can't scan with it)", reply.scans,
                                      reply.malformed_events);

            ShowLink(context, reply);

            //  The capabilities, wrapped at a word.

            const char *line = reply.capabilities;

            while (*line != '\0')
            {
                size_t length = strnlen(line, CAPABILITIES_PER_LINE);

                if (line[length] != '\0')
                {
                    while ((length > 0) && (line[length] != ' '))
                    {
                        length--;
                    }

                    length = (length == 0) ? CAPABILITIES_PER_LINE : length;
                }

                minstd::fixed_string<CAPABILITIES_PER_LINE + 1> words;

                for (size_t i = 0; i < length; i++)
                {
                    words.push_back(line[i]);
                }

                context << minstd::format(buffer, "  cap: {}\n", words.c_str());

                line += length;

                while (*line == ' ')
                {
                    line++;
                }
            }
        }

        void Status(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const WiFiRequest request = {WIFI_REQUEST_STATUS};
            WiFiStatusReply reply = {};
            size_t reply_length = 0;

            if (!Served())
            {
                ShowDriver(context);
                return;
            }

            const int result = GetChannel(ChannelId::WIFI).Call(&request, sizeof(request), &reply, sizeof(reply), reply_length, CALL_TIMEOUT);

            if ((result != CHANNEL_SUCCESS) || (reply_length != sizeof(reply)) || (reply.result != WIFI_SUCCESS) ||
                (reply.core_count > WIFI_MAX_CORES))
            {
                context << minstd::format(buffer, "wifi: the status call failed ({}, {} bytes)\n", result, reply_length);
                return;
            }

            context << minstd::format(buffer, "wifi: pins {}\n", WiFiPinout());
            context << minstd::format(buffer, "wifi: chip {:x} revision {}, SDIO {} bit at {} kHz, {} cores, {} KB RAM at {:#x}\n", reply.chip_id,
                                      reply.chip_revision, reply.bus_width, reply.bus_clock_hz / 1000, reply.core_count, reply.ram_size / 1024,
                                      reply.ram_base);

            for (uint32_t i = 0; i < reply.core_count; i++)
            {
                const WiFiCore &core = reply.cores[i];

                context << minstd::format(buffer, "  core {:#05x} rev {:>2}  base {:#010x}  wrapper {:#010x}  {}\n", core.id, core.revision,
                                          core.base, core.wrapper, CoreName(core.id));
            }

            ShowFirmware(context, reply);
        }

        const char *ScanOutcome(uint32_t outcome)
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

        void Scan(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *ssid = parser.NextToken();
            const size_t ssid_length = (ssid != nullptr) ? strnlen(ssid, WIFI_SSID_LENGTH + 1) : 0;

            if ((ssid_length > WIFI_SSID_LENGTH) || (parser.NextToken() != nullptr))
            {
                context << "Usage: wifi scan [SSID], SSID up to 32 characters, quoted if it has spaces\n";
                return;
            }

            if (!Served() || (GetWiFiLoadStatus().state != WiFiLoadState::RUNNING))
            {
                context << "wifi: the firmware isn't running (wifi start)\n";
                return;
            }

            context << "wifi: scanning\n";

            WiFiScanEntry entries[WIFI_MAX_SCAN_ENTRIES];
            const WiFiScanReport report = WiFiScan(ssid, ssid_length, entries, WIFI_MAX_SCAN_ENTRIES);

            switch (report.status)
            {
            case WiFiScanStatus::DONE:
                break;
            case WiFiScanStatus::NOT_RUNNING:
                context << "wifi: the firmware isn't running (wifi start)\n";
                return;
            case WiFiScanStatus::REFUSED:
                context << minstd::format(buffer, "wifi: the driver refused the scan ({}){}\n", report.error,
                                          (report.error == WIFI_UNSUPPORTED) ? ": this firmware's scan interface is newer than the driver's" : "");
                return;
            case WiFiScanStatus::CALL_FAILED:
                context << minstd::format(buffer, "wifi: the call to the driver failed ({})\n", report.error);
                return;
            case WiFiScanStatus::BAD_REPLY:
                context << "wifi: the driver's answer made no sense\n";
                return;
            }

            context << minstd::format(buffer, "wifi: {} network(s) in {} ms from {} report(s){}\n", report.count, report.elapsed_ms, report.results,
                                      ScanOutcome(report.outcome));

            if (report.outcome == WIFI_SCAN_FAILED)
            {
                context << minstd::format(buffer, "wifi: the firmware's status {}\n", report.firmware_status);
            }

            if (report.dropped > 0)
            {
                context << minstd::format(buffer, "wifi: {} report(s) malformed or beyond the {} kept\n", report.dropped, WIFI_MAX_SCAN_ENTRIES);
            }

            if (report.count == 0)
            {
                return;
            }

            context << minstd::format(buffer, "  {:<32}  {:<17}  {:>4}  {:>3}  {:>5}  {:>4}  {}\n", "SSID", "BSSID", "Band", "Ch", "Width", "RSSI", "Security");

            for (uint32_t i = 0; i < report.count; i++)
            {
                const WiFiScanEntry &entry = entries[i];
                char name[WIFI_SSID_LENGTH + 1];
                MACAddress::ToStringBuffer bssid;

                PrintableSsid(entry, name);

                context << minstd::format(buffer, "  {:<32}  {:<17}  {:>4}  {:>3}  {:>5}  {:>4}  {}\n", (entry.ssid_length == 0) ? "(hidden)" : name,
                                          MACAddress(entry.bssid).ToString(bssid),
                                          (entry.band == WIFI_BAND_2G)   ? "2.4"
                                          : (entry.band == WIFI_BAND_5G) ? "5"
                                                                         : "?",
                                          entry.channel, entry.bandwidth_mhz, entry.rssi, WiFiSecurityName(entry.security));
            }
        }
        //  "band" can't be a passphrase, which has at least 8 characters.

        void Join(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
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
                context << "Usage: wifi join SSID [PASSPHRASE] [band 2.4|5], SSID up to 32 characters, PASSPHRASE 8-63 characters or 64\n"
                           "       hex digits, either quoted if it has spaces; a band named is the only one this network's joins use\n";
                return;
            }

            if (!Served() || (GetWiFiLoadStatus().state != WiFiLoadState::RUNNING))
            {
                context << "wifi: the firmware isn't running (wifi start)\n";
                return;
            }

            char name[WIFI_SSID_LENGTH + 1];

            PrintableSsid(ssid, ssid_length, name);
            context << minstd::format(buffer, "wifi: looking for '{}'\n", name);

            const WiFiJoinReport report = WiFiJoin(ssid, ssid_length, passphrase, passphrase_length, band);
            MACAddress::ToStringBuffer bssid;

            switch (report.status)
            {
            case WiFiJoinStatus::JOINED:
                context << minstd::format(buffer, "wifi: joined '{}' in {} ms: BSSID {}, channel {}, {}, {}\n", name, report.elapsed_ms,
                                          MACAddress(report.link.bssid).ToString(bssid), report.network.channel, BandName(report.network.band),
                                          WiFiSecurityName(report.network.security));
                break;
            case WiFiJoinStatus::NOT_RUNNING:
                context << "wifi: the firmware isn't running (wifi start)\n";
                break;
            case WiFiJoinStatus::SCAN_FAILED:
                context << minstd::format(buffer, "wifi: the scan before the join failed ({}, {})\n", static_cast<uint32_t>(report.scan.status),
                                          report.scan.error);
                break;
            case WiFiJoinStatus::CANNOT_JOIN:
                context << minstd::format(buffer, "wifi: '{}': {}\n", name, ToString(report.choice.result));
                break;
            case WiFiJoinStatus::REFUSED:
                context << minstd::format(buffer, "wifi: the driver refused the join ({}, step {})\n", report.error, report.detail);
                break;
            case WiFiJoinStatus::CALL_FAILED:
                context << minstd::format(buffer, "wifi: the call to the driver failed ({})\n", report.error);
                break;
            case WiFiJoinStatus::BAD_REPLY:
                context << "wifi: the driver's answer made no sense\n";
                break;
            case WiFiJoinStatus::FAILED:
                context << minstd::format(buffer, "wifi: joining '{}' failed after {} ms: {} (event {}, status {}, reason {})\n", name, report.elapsed_ms,
                                          WiFiLinkCauseName(report.link.cause), report.link.event, report.link.event_status, report.link.event_reason);
                break;
            case WiFiJoinStatus::NO_ANSWER:
                context << minstd::format(buffer, "wifi: the driver never said how the join went ({} ms)\n", report.elapsed_ms);
                break;
            case WiFiJoinStatus::SUPERSEDED:
                context << "wifi: another join or a leave came first\n";
                break;
            }
        }

        void Band(CommandParser &parser, CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const char *name = parser.NextToken();
            uint32_t band = 0;

            if ((name != nullptr) && (!ParseWiFiBand(name, strnlen(name, 8), band) || (parser.NextToken() != nullptr)))
            {
                context << "Usage: wifi band [2.4|5|any]: the band joins prefer when they don't name one\n";
                return;
            }

            if (name != nullptr)
            {
                SetWiFiPreferredBand(band);
            }

            band = GetWiFiPreferredBand();
            context << minstd::format(buffer, "wifi: joins that name no band prefer {}\n", (band != 0) ? BandName(static_cast<uint8_t>(band)) : "none");
        }

        void Leave(CLISessionContext &context)
        {
            context << (WiFiLeave() ? "wifi: left the network\n" : "wifi: the network is forgotten; the driver wasn't running to tell\n");
        }
    } // namespace

    void CLIWiFiCommand::ProcessToken(CommandParser &parser, CLISessionContext &context) const
    {
        const char *token = parser.NextToken();

        if (!WiFiPresent())
        {
            context << "wifi: no WiFi chip here\n";
            return;
        }

        if (Matches(token, "start"))
        {
            Start(parser, context);
        }
        else if (Matches(token, "stop"))
        {
            StopDriver(DriverId::WIFI);
            context << "wifi: stopping the driver\n";
        }
        else if (Matches(token, "status"))
        {
            Status(context);
        }
        else if (Matches(token, "scan"))
        {
            Scan(parser, context);
        }
        else if (Matches(token, "join"))
        {
            Join(parser, context);
        }
        else if (Matches(token, "leave"))
        {
            Leave(context);
        }
        else if (Matches(token, "band"))
        {
            Band(parser, context);
        }
        else
        {
            context << "Usage: wifi start [COUNTRY] | stop | status | scan [SSID] | join SSID [PASSPHRASE] [band 2.4|5] | leave |\n"
                       "       band [2.4|5|any]\n";
        }
    }
} // namespace cli::commands
