// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/wifi_requests.h"

#include <algorithm>
#include <array>
#include <string.h>

#include <secret_bytes.h>

#include "devices/log.h"
#include "devices/wifi_chip.h"
#include "devices/wifi_join.h"
#include "devices/wifi_proxy.h"
#include "services/program_manager.h"
#include "task/mutex.h"
#include "task/request_task.h"
#include "task/tasks.h"

namespace
{
    task::Mutex last_lock;
    WiFiResult last_result = {};
    WiFiNetworks last_networks;

    template <size_t N>
    void SetText(char (&field)[N], minstd::string_view text)
    {
        memset(field, 0, N);
        memcpy(field, text.data(), minstd::min<size_t>(text.length(), N - 1));
    }

    void Scan(const ManagementWiFi &request, WiFiResult &result)
    {
        minstd::array<WiFiScanEntry, WIFI_MAX_SCAN_ENTRIES> entries;
        const WiFiScanReport report = WiFiScan(request.ssid_, request.ssid_length_, entries.data(), entries.size());

        result.done_ = (report.status == WiFiScanStatus::DONE) ? 1 : 0;
        SetText(result.problem_, minstd::string_view(Problem(report)));
        result.error_ = report.error;
        result.elapsed_ms_ = report.elapsed_ms;
        result.scan_outcome_ = report.outcome;
        result.scan_status_ = report.firmware_status;
        result.scan_reports_ = report.results;
        result.scan_dropped_ = report.dropped;

        LockGuard guard(last_lock);

        last_networks.clear();

        for (uint32_t i = 0; i < report.count; i++)
        {
            last_networks.push_back(entries[i]);
        }
    }

    void Join(const ManagementWiFi &request, WiFiResult &result)
    {
        const WiFiJoinReport report = WiFiJoin(request.ssid_, request.ssid_length_, request.passphrase_, request.passphrase_length_, request.band_);

        result.done_ = (report.status == WiFiJoinStatus::JOINED) ? 1 : 0;
        SetText(result.problem_, minstd::string_view(Problem(report)));
        result.error_ = (report.status == WiFiJoinStatus::SCAN_FAILED) ? report.scan.error : report.error;
        result.detail_ = report.detail;
        result.elapsed_ms_ = report.elapsed_ms;
        result.network_ = report.network;
        result.link_ = report.link;
    }

    void Leave(WiFiResult &result)
    {
        result.done_ = WiFiLeave() ? 1 : 0;
        SetText(result.problem_, minstd::string_view((result.done_ != 0) ? "" : "the driver wasn't running to tell"));
    }

    class WiFiRequestTask final : public task::RequestTask<ManagementWiFi>
    {
    private:
        void Perform(ManagementWiFi &request) override
        {
            WiFiResult result = {.action_ = request.action_};

            switch (request.action_)
            {
            case WIFI_ACTION_SCAN:
                Scan(request, result);
                break;
            case WIFI_ACTION_JOIN:
                Join(request, result);
                break;
            default:
                Leave(result);
                break;
            }

            minimalcrypto::wipe(request);

            LockGuard guard(last_lock);

            last_result = result;
        }
    };

    WiFiRequestTask request_task;

    bool CapitalLetter(char c)
    {
        return (c >= 'A') && (c <= 'Z');
    }

    bool ValidCountry(const char (&country)[WIFI_COUNTRY_LENGTH])
    {
        const bool none = (country[0] == '\0') && (country[1] == '\0');

        return (none || (CapitalLetter(country[0]) && CapitalLetter(country[1]))) && (country[2] == '\0') && (country[3] == '\0');
    }

    bool ValidJoin(const ManagementWiFi &request)
    {
        return (request.ssid_length_ != 0) && ((request.passphrase_length_ == 0) || ValidWiFiPassphrase(request.passphrase_, request.passphrase_length_));
    }
} // namespace

bool StartWiFiRequests()
{
    if (WiFiPresent() && task::GetTaskManager().ForkKernelTask(&request_task, task::TaskDefinition{"wifi requests"}).Failed())
    {
        LogError("The task for WiFi requests could not be started\n");
        return false;
    }

    return true;
}

int RequestWiFi(const ManagementWiFi &request, const UUID &asker)
{
    if (!WiFiPresent())
    {
        return MANAGEMENT_NOT_FOUND;
    }

    if ((request.band_ > WIFI_BAND_5G) || (request.ssid_length_ > WIFI_SSID_LENGTH) || (request.passphrase_length_ > WIFI_PASSPHRASE_LENGTH))
    {
        return MANAGEMENT_BAD_REQUEST;
    }

    switch (request.action_)
    {
    case WIFI_ACTION_START:
        if (!ValidCountry(request.country_))
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        SetWiFiCountry(request.country_);
        StartProgram(ProgramId::WIFI);
        return MANAGEMENT_SUCCESS;

    case WIFI_ACTION_STOP:
        StopProgram(ProgramId::WIFI);
        return MANAGEMENT_SUCCESS;

    case WIFI_ACTION_PREFER_BAND:
        SetWiFiPreferredBand(request.band_);
        return MANAGEMENT_SUCCESS;

    case WIFI_ACTION_JOIN:
        if (!ValidJoin(request))
        {
            return MANAGEMENT_BAD_REQUEST;
        }

        [[fallthrough]];

    case WIFI_ACTION_SCAN:
    case WIFI_ACTION_LEAVE:
        return request_task.Start(request, asker) ? MANAGEMENT_SUCCESS : MANAGEMENT_BUSY;

    default:
        return MANAGEMENT_BAD_REQUEST;
    }
}

bool WiFiRequestRunning()
{
    return request_task.Running();
}

WiFiResult LastWiFiResult()
{
    LockGuard guard(last_lock);

    return last_result;
}

WiFiNetworks LastWiFiNetworks()
{
    LockGuard guard(last_lock);

    return last_networks;
}
