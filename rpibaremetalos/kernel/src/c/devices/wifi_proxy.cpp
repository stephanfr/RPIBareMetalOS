// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/wifi_proxy.h"

#include <atomic>
#include <buffer>
#include <string.h>

#include <minimaltcpip.h>

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "devices/wifi_chip.h"
#include "devices/wifi_scan.h"
#include "filesystem/filesystems.h"
#include "heaps.h"
#include "net/network.h"
#include "net/ring_network_interface.h"
#include "services/driver_manager.h"
#include "task/channels.h"
#include "task/io_doorbell.h"
#include "task/mutex.h"
#include "task/runnable.h"
#include "task/task_impl.h"
#include "task/tasks.h"
#include "uapi/wifi.h"

namespace
{
    using minimaltcpip::dhcp_client;
    using minimaltcpip::mac_address;
    using minstd::chrono::duration_cast;
    using minstd::chrono::microseconds;
    using minstd::chrono::milliseconds;

    //  A chunk writes 64 KB into the chip's RAM and reads it back, through EL2's traps: under a second on a Pi 4.  The
    //      start waits up to 5 s for the clock and 5 s for function 2, then loads the CLM in 1,400-byte pieces.

    constexpr milliseconds LOAD_TIMEOUT(10000);
    constexpr milliseconds START_TIMEOUT(30000);

    //  The driver gives up on a scan after about 20 s and posts that it is done either way.

    constexpr milliseconds SCAN_CALL_TIMEOUT(3000);
    constexpr milliseconds SCAN_WAIT(25000);

    //  A join sends up to eight control requests of a second each, after draining a link it interrupts.  The driver
    //      gives up on a join after about 20 s and posts that it failed.

    constexpr milliseconds JOIN_CALL_TIMEOUT(10000);
    constexpr milliseconds JOIN_WAIT(30000);
    constexpr milliseconds LEAVE_TIMEOUT(3000);

    //  After a loss, time for the firmware to reconnect by itself; joins that fail back off to five minutes.

    constexpr uint64_t REJOIN_DELAY_MS = 5000;
    constexpr uint64_t MAX_REJOIN_DELAY_MS = 300000;
    constexpr uint32_t MAX_BACKOFF_SHIFT = 6;

    struct FirmwareFile
    {
        uint32_t file;
        const char *path;
        uint32_t max_size;
        bool required;              //  the firmware runs without the CLM, though it may refuse some channels
    };

    const FirmwareFile FILES[] = {
        {WIFI_FILE_FIRMWARE, WIFI_FIRMWARE_IMAGE_PATH, WIFI_MAX_FIRMWARE, true},
        {WIFI_FILE_NVRAM, WIFI_FIRMWARE_NVRAM_PATH, WIFI_MAX_NVRAM, true},
        {WIFI_FILE_CLM, WIFI_FIRMWARE_CLM_PATH, WIFI_MAX_CLM, false},
    };

    task::IODoorbell wifi_doorbell;
    minstd::atomic<bool> chip_ready{false};

    task::Mutex scan_lock;          //  one scan at a time, so scan_doorbell has one waiter
    task::IODoorbell scan_doorbell;
    minstd::atomic<uint32_t> scan_done{0};      //  the scan number the driver last posted done; 0 for none

    task::Mutex status_lock;        //  status and country; the WiFi task writes, the CLI reads
    WiFiLoadStatus status = {WiFiLoadState::IDLE, nullptr, nullptr, 0, 0, 0, 0, false};
    char country[WIFI_COUNTRY_LENGTH] = {};

    //  The network to join again, and when.  Holds the passphrase: wiped when forgotten.

    struct WantedNetwork
    {
        bool wanted;
        char ssid[WIFI_SSID_LENGTH];
        size_t ssid_length;
        char passphrase[WIFI_PASSPHRASE_LENGTH];
        size_t passphrase_length;
        uint32_t band;                  //  the band its joins require, WIFI_BAND_*; 0 for none
        uint32_t failures;
        bool retry_due;
        uint64_t retry_at_ms;
    };

    task::Mutex wanted_lock;
    WantedNetwork wanted = {};
    uint32_t wanted_generation = 0;     //  counts each forgetting, so a join queued behind another can tell
    uint32_t preferred_band = 0;        //  under wanted_lock: for joins that require none

    task::Mutex join_lock;          //  one join at a time, so join_doorbell has one waiter
    task::IODoorbell join_doorbell;
    WiFiScanEntry join_entries[WIFI_MAX_SCAN_ENTRIES];      //  under join_lock

    task::Mutex link_lock;          //  the driver's last link post, and the network it is about
    WiFiLinkPost link = {};
    uint32_t link_changes = 0;
    char link_ssid[WIFI_SSID_LENGTH + 1] = {};

    //  Stores the compiler can't drop as dead, for anything that held a passphrase.

    void Wipe(void *memory, size_t length)
    {
        volatile uint8_t *bytes = static_cast<volatile uint8_t *>(memory);

        for (size_t i = 0; i < length; i++)
        {
            bytes[i] = 0;
        }
    }

    void Forget()
    {
        LockGuard guard(wanted_lock);

        Wipe(&wanted, sizeof(wanted));
        wanted_generation++;
    }

    uint32_t WantedGeneration()
    {
        LockGuard guard(wanted_lock);

        return wanted_generation;
    }

    constexpr uint32_t ANY_GENERATION = 0xFFFFFFFF;

    uint64_t NowMs()
    {
        return static_cast<uint64_t>(duration_cast<milliseconds>(PhysicalTimer::Now().time_since_epoch()).count());
    }

    void SetState(WiFiLoadState state, const char *file = nullptr, const char *problem = nullptr, int32_t error = 0, uint32_t detail = 0)
    {
        LockGuard guard(status_lock);

        status.state = state;
        status.file = file;
        status.problem = problem;
        status.error = error;
        status.detail = detail;
    }

    class WiFiListener : public task::ChannelListener
    {
    public:
        //  The packet ring's posts belong to wlan0, which judges them; other kinds a driver can post do no harm.

        void Posted(const uint8_t *message, size_t length) override
        {
            uint32_t kind = 0;

            if (length >= sizeof(kind))
            {
                memcpy(&kind, message, sizeof(kind));
            }

            if ((kind == PACKET_RING_POST_STATUS) || (kind == PACKET_RING_POST_RECEIVED))
            {
                const RingNetworkInterfaceResult interface = GetWiFiInterface();

                if (interface)
                {
                    interface->Posted(message, length);
                }
            }
            else if ((kind == WIFI_POST_CHIP_READY) && (length >= sizeof(WiFiReadyPost)))
            {
                chip_ready.store(true, minstd::memory_order_release);
                wifi_doorbell.Ring();
            }
            else if ((kind == WIFI_POST_SCAN_DONE) && (length >= sizeof(WiFiScanDonePost)))
            {
                WiFiScanDonePost done;

                memcpy(&done, message, sizeof(done));
                scan_done.store(done.scan, minstd::memory_order_release);
                scan_doorbell.Ring();
            }
            else if ((kind == WIFI_POST_LINK) && (length >= sizeof(WiFiLinkPost)))
            {
                WiFiLinkPost post;

                memcpy(&post, message, sizeof(post));

                if (((post.state != WIFI_LINK_UP) && (post.state != WIFI_LINK_DOWN)) || (post.cause > WIFI_CAUSE_LAST))
                {
                    return;
                }

                {
                    LockGuard guard(link_lock);

                    link = post;
                    link_changes++;
                }

                join_doorbell.Ring();
                wifi_doorbell.Ring();
            }
        }

        //  A scan waiting on the driver stops waiting; its results call then fails.

        void Released() override
        {
            const RingNetworkInterfaceResult interface = GetWiFiInterface();

            if (interface)
            {
                interface->Released();
            }

            scan_doorbell.Ring();

            //  The next driver numbers its joins from 1 again.

            {
                LockGuard guard(link_lock);

                link.state = WIFI_LINK_DOWN;
                link.join = 0;
            }

            join_doorbell.Ring();

            LockGuard guard(status_lock);

            if (status.state != WiFiLoadState::NO_FIRMWARE)
            {
                status.state = WiFiLoadState::IDLE;
            }
        }
    };

    WiFiListener listener;

    //  A call that failed: one that timed out leaves a driver presumed hung, which is restarted.

    void CallFailed(const char *file, const char *what, int result)
    {
        LogError("WiFi: %s %s: channel result %d\n", what, file, result);
        SetState(WiFiLoadState::FAILED, file, "the call to the driver failed", result);

        if (result == CHANNEL_TIMED_OUT)
        {
            RestartDriver(DriverId::WIFI);
        }
    }

    //  False if the load can't go on; a missing optional file is passed over.

    bool SendFile(const FirmwareFile &firmware, minstd::heap_buffer<uint8_t> &chunk, bool &sent)
    {
        sent = false;

        auto file = filesystems::OpenOnBootPartition(firmware.path);

        if (file.Failed())
        {
            if (!firmware.required)
            {
                LogWarning("WiFi: %s is missing: the firmware may refuse some channels\n", firmware.path);
                return true;
            }

            LogError("WiFi: %s is missing: the WiFi driver stops (make wifi-firmware puts it on the image)\n", firmware.path);
            SetState(WiFiLoadState::NO_FIRMWARE, firmware.path, "missing");
            StopDriver(DriverId::WIFI);
            return false;
        }

        auto size = file->Size();

        if (size.Failed() || (size.Value() == 0) || (size.Value() > firmware.max_size))
        {
            LogError("WiFi: %s is empty, too large or unreadable: the WiFi driver stops\n", firmware.path);
            SetState(WiFiLoadState::NO_FIRMWARE, firmware.path, "empty, too large or unreadable");
            StopDriver(DriverId::WIFI);
            return false;
        }

        const uint32_t total = static_cast<uint32_t>(size.Value());

        for (uint32_t offset = 0; offset < total;)
        {
            chunk.clear();

            //  Read() reports success for a short read too, so the length counts.

            if ((file->Read(chunk) != filesystems::FilesystemResultCodes::SUCCESS) || (chunk.size() == 0))
            {
                LogError("WiFi: %s could not be read past byte %u\n", firmware.path, offset);
                SetState(WiFiLoadState::NO_FIRMWARE, firmware.path, "unreadable");
                StopDriver(DriverId::WIFI);
                return false;
            }

            const uint32_t length = (chunk.size() < total - offset) ? static_cast<uint32_t>(chunk.size()) : total - offset;
            const WiFiLoadRequest request = {WIFI_REQUEST_LOAD, firmware.file, offset, total};
            WiFiResultReply reply = {};
            task::ChannelCall call;

            call.request = &request;
            call.request_length = sizeof(request);
            call.reply = &reply;
            call.reply_capacity = sizeof(reply);
            call.data_out = chunk.data();
            call.data_out_length = length;

            const int result = GetChannel(ChannelId::WIFI).Call(call, LOAD_TIMEOUT);

            if (result != CHANNEL_SUCCESS)
            {
                CallFailed(firmware.path, "loading", result);
                return false;
            }

            if ((call.reply_length != sizeof(reply)) || (reply.result != WIFI_SUCCESS))
            {
                LogError("WiFi: the driver refused %s at byte %u: %d, detail %u\n", firmware.path, offset, reply.result, reply.detail);
                SetState(WiFiLoadState::FAILED, firmware.path, "the driver refused it", reply.result, reply.detail);
                return false;
            }

            offset += length;
        }

        file->Close();
        sent = true;

        return true;
    }

    void Start(bool clm_loaded, uint64_t started_ms)
    {
        WiFiStartRequest request = {};
        WiFiResultReply reply = {};
        size_t reply_length = 0;

        request.kind = WIFI_REQUEST_START;
        request.mac_valid = WiFiMacAddress(request.mac) ? 1 : 0;

        {
            LockGuard guard(status_lock);

            memcpy(request.country, country, sizeof(request.country));
        }

        const int result = GetChannel(ChannelId::WIFI).Call(&request, sizeof(request), &reply, sizeof(reply), reply_length, START_TIMEOUT);

        if (result != CHANNEL_SUCCESS)
        {
            CallFailed("the firmware", "starting", result);
            return;
        }

        if ((reply_length != sizeof(reply)) || (reply.result != WIFI_SUCCESS))
        {
            LogError("WiFi: the firmware did not start: %d, detail %u\n", reply.result, reply.detail);
            SetState(WiFiLoadState::FAILED, WIFI_FIRMWARE_IMAGE_PATH, "the firmware did not start", reply.result, reply.detail);
            return;
        }

        LockGuard guard(status_lock);

        status.state = WiFiLoadState::RUNNING;
        status.load_ms = NowMs() - started_ms;
        status.clm_loaded = clm_loaded;

        LogInfo("WiFi: the firmware runs, loaded in %u ms\n", static_cast<uint32_t>(status.load_ms));
    }

    void Load()
    {
        const uint64_t started_ms = NowMs();
        bool clm_loaded = false;

        {
            LockGuard guard(status_lock);

            status.state = WiFiLoadState::LOADING;
            status.file = nullptr;
            status.problem = nullptr;
            status.error = 0;
            status.detail = 0;
            status.loads++;
            status.clm_loaded = false;
        }

        minstd::heap_buffer<uint8_t> chunk(__os_dynamic_heap_resource, WIFI_MAX_CHUNK);

        if (chunk.buffer_size() != WIFI_MAX_CHUNK)
        {
            SetState(WiFiLoadState::FAILED, nullptr, "no memory for a chunk");
            return;
        }

        for (const FirmwareFile &firmware : FILES)
        {
            bool sent = false;

            if (!SendFile(firmware, chunk, sent))
            {
                return;
            }

            clm_loaded = clm_loaded || (sent && (firmware.file == WIFI_FILE_CLM));
        }

        Start(clm_loaded, started_ms);
    }

    WiFiLinkPost GetLink()
    {
        LockGuard guard(link_lock);

        return link;
    }

    bool FirmwareRunning()
    {
        return GetWiFiLoadStatus().state == WiFiLoadState::RUNNING;
    }

    //  Scans for the network, chooses its security, sends the join and waits for the driver's word on it.  A join for
    //      a 'generation' of the network wanted is dropped if that was forgotten while it waited its turn.

    //  'band' is the band the join requires, or 0 for the preferred band if the network is on it, any band if not.  The
    //      driver joins the BSS chosen, so the band chosen is the band joined.

    WiFiJoinReport Join(const char *ssid, size_t ssid_length, const char *passphrase, size_t passphrase_length, uint32_t band,
                        uint32_t generation)
    {
        WiFiJoinReport report = {};
        LockGuard guard(join_lock);
        const uint64_t started_ms = NowMs();

        if ((generation != ANY_GENERATION) && (generation != WantedGeneration()))
        {
            report.status = WiFiJoinStatus::SUPERSEDED;
            return report;
        }

        report.status = WiFiJoinStatus::NOT_RUNNING;

        if (!FirmwareRunning())
        {
            return report;
        }

        if ((ssid_length == 0) || (ssid_length > WIFI_SSID_LENGTH) || (passphrase_length > WIFI_PASSPHRASE_LENGTH))
        {
            report.status = WiFiJoinStatus::REFUSED;
            report.error = WIFI_BAD_REQUEST;
            return report;
        }

        report.scan = WiFiScan(ssid, ssid_length, join_entries, WIFI_MAX_SCAN_ENTRIES);

        if (report.scan.status != WiFiScanStatus::DONE)
        {
            report.status = (report.scan.status == WiFiScanStatus::NOT_RUNNING) ? WiFiJoinStatus::NOT_RUNNING : WiFiJoinStatus::SCAN_FAILED;
            return report;
        }

        report.choice = ChooseWiFiJoin(join_entries, report.scan.count, ssid, ssid_length, passphrase_length != 0,
                                       (band != 0) ? band : GetWiFiPreferredBand(), band != 0);

        if (report.choice.result != WiFiJoinChoiceResult::NOT_FOUND)
        {
            report.network = join_entries[report.choice.entry];
        }

        if (report.choice.result != WiFiJoinChoiceResult::JOIN)
        {
            report.status = WiFiJoinStatus::CANNOT_JOIN;
            return report;
        }

        WiFiJoinRequest request = {};

        request.kind = WIFI_REQUEST_JOIN;
        request.security = report.choice.security;
        request.ciphers = report.choice.ciphers;
        request.ssid_length = static_cast<uint32_t>(ssid_length);
        memcpy(request.ssid, ssid, ssid_length);
        memcpy(request.bssid, report.network.bssid, sizeof(request.bssid));

        if (request.security == WIFI_JOIN_WPA2_PSK)
        {
            request.passphrase_length = static_cast<uint32_t>(passphrase_length);
            memcpy(request.passphrase, passphrase, passphrase_length);
        }

        {
            LockGuard link_guard(link_lock);

            PrintableSsid(ssid, ssid_length, link_ssid);
        }

        task::Channel &channel = GetChannel(ChannelId::WIFI);
        WiFiResultReply started = {};
        size_t reply_length = 0;
        const int result = channel.Call(&request, sizeof(request), &started, sizeof(started), reply_length, JOIN_CALL_TIMEOUT);

        Wipe(&request, sizeof(request));

        if (result != CHANNEL_SUCCESS)
        {
            report.status = WiFiJoinStatus::CALL_FAILED;
            report.error = result;

            if (result == CHANNEL_TIMED_OUT)
            {
                RestartDriver(DriverId::WIFI);
            }

            return report;
        }

        if ((reply_length != sizeof(started)) || (started.result != WIFI_SUCCESS))
        {
            report.status = (reply_length == sizeof(started)) ? WiFiJoinStatus::REFUSED : WiFiJoinStatus::BAD_REPLY;
            report.error = started.result;
            report.detail = started.detail;
            return report;
        }

        //  The driver's join number is in 'detail'.  A post for an earlier join, or a ring left from one, goes round.

        const uint64_t deadline_ms = started_ms + static_cast<uint64_t>(JOIN_WAIT.count());
        bool answered = false;

        for (uint64_t now_ms = NowMs();; now_ms = NowMs())
        {
            const WiFiLinkPost post = GetLink();

            if ((post.join != 0) && (post.join == started.detail))
            {
                report.link = post;
                answered = true;
            }

            if (answered || (channel.Server() == 0) || (now_ms >= deadline_ms))
            {
                break;
            }

            join_doorbell.Wait(task::WaitReason::EVENT, microseconds((deadline_ms - now_ms) * 1000));
        }

        report.elapsed_ms = NowMs() - started_ms;

        if (!answered)
        {
            report.status = WiFiJoinStatus::NO_ANSWER;
        }
        else
        {
            report.status = (report.link.state == WIFI_LINK_UP) ? WiFiJoinStatus::JOINED : WiFiJoinStatus::FAILED;
        }

        return report;
    }

    const char *JoinProblem(const WiFiJoinReport &report)
    {
        switch (report.status)
        {
        case WiFiJoinStatus::JOINED:
            return "joined";
        case WiFiJoinStatus::NOT_RUNNING:
            return "the firmware isn't running";
        case WiFiJoinStatus::SCAN_FAILED:
            return "the scan before the join failed";
        case WiFiJoinStatus::CANNOT_JOIN:
            return ToString(report.choice.result);
        case WiFiJoinStatus::REFUSED:
            return "the driver refused the join";
        case WiFiJoinStatus::CALL_FAILED:
            return "the call to the driver failed";
        case WiFiJoinStatus::BAD_REPLY:
            return "the driver's answer made no sense";
        case WiFiJoinStatus::FAILED:
            return WiFiLinkCauseName(report.link.cause);
        case WiFiJoinStatus::NO_ANSWER:
            return "the driver never said how the join went";
        case WiFiJoinStatus::SUPERSEDED:
            return "another join or a leave came first";
        }

        return "unknown";
    }

    void ScheduleJoin(uint64_t delay_ms)
    {
        LockGuard guard(wanted_lock);

        if (wanted.wanted)
        {
            wanted.retry_due = true;
            wanted.retry_at_ms = NowMs() + delay_ms;
        }
    }

    //  Until the next join is due: 0 if it is, -1 if none is.

    int64_t UntilJoinMs()
    {
        LockGuard guard(wanted_lock);
        const uint64_t now_ms = NowMs();

        if (!wanted.wanted || !wanted.retry_due)
        {
            return -1;
        }

        return (wanted.retry_at_ms > now_ms) ? static_cast<int64_t>(wanted.retry_at_ms - now_ms) : 0;
    }

    //  The network wanted, joined again.  A join that fails is tried again later, unless the network was forgotten or
    //      replaced meanwhile.  The link may have come back by itself, or the firmware may have gone, whose successor
    //      schedules a join of its own.

    void Rejoin()
    {
        WantedNetwork network;
        uint32_t generation;

        {
            LockGuard guard(wanted_lock);

            network = wanted;
            generation = wanted_generation;
            wanted.retry_due = false;
        }

        if (!network.wanted || !FirmwareRunning() || (GetLink().state == WIFI_LINK_UP))
        {
            Wipe(&network, sizeof(network));
            return;
        }

        char name[WIFI_SSID_LENGTH + 1];

        PrintableSsid(network.ssid, network.ssid_length, name);
        LogInfo("WiFi: joining '%s'\n", name);

        const WiFiJoinReport report =
            Join(network.ssid, network.ssid_length, network.passphrase, network.passphrase_length, network.band, generation);
        uint64_t delay_ms = 0;

        {
            LockGuard guard(wanted_lock);

            if (!wanted.wanted || (wanted_generation != generation))
            {
                Wipe(&network, sizeof(network));
                return;
            }

            if (report.status == WiFiJoinStatus::JOINED)
            {
                wanted.failures = 0;
            }
            else
            {
                const uint32_t shift = (wanted.failures < MAX_BACKOFF_SHIFT) ? wanted.failures : MAX_BACKOFF_SHIFT;

                wanted.failures++;
                delay_ms = REJOIN_DELAY_MS << shift;
                delay_ms = (delay_ms < MAX_REJOIN_DELAY_MS) ? delay_ms : MAX_REJOIN_DELAY_MS;
                wanted.retry_due = true;
                wanted.retry_at_ms = NowMs() + delay_ms;
            }
        }

        Wipe(&network, sizeof(network));

        if (report.status != WiFiJoinStatus::JOINED)
        {
            LogWarning("WiFi: joining '%s' failed: %s; trying again in %u s\n", name, JoinProblem(report), static_cast<uint32_t>(delay_ms / 1000));
        }
    }

    bool DhcpRunning(const DhcpStatusResult &status)
    {
        return status.has_value();
    }

    //  On link up wlan0 asks for a lease, unless it was configured by hand (`net up`) or still holds one from before
    //      the link went down.  A client still without one starts again, its back-off forgotten.

    void StartWiFiDhcp()
    {
        if (!GetWiFiInterface())
        {
            return;
        }

        const DhcpStatusResult status = GetDhcpStatus(WIFI_INTERFACE_NAME);
        const ConfigurationResult configuration = GetNetworkInterfaceConfiguration(WIFI_INTERFACE_NAME);
        const bool configured = configuration || (configuration.result_code() == NetworkResult::NO_ADDRESS);
        const bool dhcp = DhcpRunning(status);
        const bool leased = dhcp && ((status->state_ == dhcp_client::client_state::BOUND) || (status->state_ == dhcp_client::client_state::RENEWING) ||
                                     (status->state_ == dhcp_client::client_state::REBINDING));

        if (configured && (!dhcp || leased))
        {
            return;
        }

        if (StartDhcp(WIFI_INTERFACE_NAME) == NetworkResult::SUCCESS)
        {
            LogInfo("WiFi: asking for an address on %.*s by DHCP\n", static_cast<int>(WIFI_INTERFACE_NAME.size()), WIFI_INTERFACE_NAME.data());
        }
    }

    //  Before joining another network, or leaving: the lease goes back while the link can still carry the release.

    void ReleaseWiFiDhcp()
    {
        if (DhcpRunning(GetDhcpStatus(WIFI_INTERFACE_NAME)))
        {
            DeconfigureNetworkInterface(WIFI_INTERFACE_NAME);
        }
    }

    //  Logs the link's changes since 'logged', and after a loss schedules a join.  Only the latest change is seen.

    uint32_t ReportLink(uint32_t logged)
    {
        WiFiLinkPost post;
        uint32_t changes;
        char name[WIFI_SSID_LENGTH + 1];

        {
            LockGuard guard(link_lock);

            post = link;
            changes = link_changes;
            memcpy(name, link_ssid, sizeof(name));
        }

        if (changes == logged)
        {
            return logged;
        }

        if (post.state == WIFI_LINK_UP)
        {
            LogInfo("WiFi: link up on '%s', BSSID %s\n", name, mac_address(post.bssid).to_string().c_str());
            StartWiFiDhcp();
        }
        else if (post.cause == WIFI_CAUSE_LOST)
        {
            LogWarning("WiFi: link down on '%s': %s (event %u, status %u, reason %u)\n", name, WiFiLinkCauseName(post.cause), post.event,
                       post.event_status, post.event_reason);
            ScheduleJoin(REJOIN_DELAY_MS);
        }
        else
        {
            LogInfo("WiFi: link down on '%s': %s (event %u, status %u, reason %u)\n", name, WiFiLinkCauseName(post.cause), post.event,
                    post.event_status, post.event_reason);
        }

        return changes;
    }

    class WiFiTask : public Runnable
    {
    public:
        void Run() override
        {
            uint32_t logged = 0;

            for (;;)
            {
                const int64_t until_join_ms = UntilJoinMs();

                if (until_join_ms < 0)
                {
                    wifi_doorbell.Wait(task::WaitReason::EVENT);
                }
                else if (until_join_ms > 0)
                {
                    wifi_doorbell.Wait(task::WaitReason::EVENT, microseconds(until_join_ms * 1000));
                }

                if (chip_ready.exchange(false, minstd::memory_order_acq_rel))
                {
                    Load();

                    if (FirmwareRunning())
                    {
                        ScheduleJoin(0);
                    }
                }

                logged = ReportLink(logged);

                if (UntilJoinMs() == 0)
                {
                    Rejoin();
                }
            }
        }
    };

    WiFiTask wifi_task;
} // namespace

void InitializeWiFi()
{
    SetChannelListener(ChannelId::WIFI, &listener);
}

bool StartWiFiTask()
{
    if (!WiFiPresent())
    {
        return true;
    }

    if (task::GetTaskManager().ForkKernelTask(&wifi_task, task::TaskDefinition{"wifi"}).Failed())
    {
        LogError("The WiFi task could not be started\n");
        return false;
    }

    return true;
}

void SetWiFiCountry(const char *code)
{
    LockGuard guard(status_lock);

    memset(country, 0, sizeof(country));

    for (size_t i = 0; (code != nullptr) && (i < 2) && (code[i] != '\0'); i++)
    {
        country[i] = code[i];
    }
}

WiFiScanReport WiFiScan(const char *ssid, size_t ssid_length, WiFiScanEntry *entries, uint32_t capacity)
{
    WiFiScanReport report = {WiFiScanStatus::NOT_RUNNING, 0, WIFI_SCAN_NONE, 0, 0, 0, 0, 0};
    LockGuard guard(scan_lock);

    if ((GetWiFiLoadStatus().state != WiFiLoadState::RUNNING) || (ssid_length > WIFI_SSID_LENGTH))
    {
        return report;
    }

    task::Channel &channel = GetChannel(ChannelId::WIFI);
    const uint64_t started_ms = NowMs();
    WiFiScanRequest request = {};
    WiFiResultReply started = {};
    size_t reply_length = 0;

    request.kind = WIFI_REQUEST_SCAN;
    request.ssid_length = static_cast<uint32_t>(ssid_length);
    memcpy(request.ssid, ssid, ssid_length);

    scan_done.store(0, minstd::memory_order_release);

    int result = channel.Call(&request, sizeof(request), &started, sizeof(started), reply_length, SCAN_CALL_TIMEOUT);

    if (result != CHANNEL_SUCCESS)
    {
        report.status = WiFiScanStatus::CALL_FAILED;
        report.error = result;

        if (result == CHANNEL_TIMED_OUT)
        {
            RestartDriver(DriverId::WIFI);
        }

        return report;
    }

    if ((reply_length != sizeof(started)) || (started.result != WIFI_SUCCESS))
    {
        report.status = (reply_length == sizeof(started)) ? WiFiScanStatus::REFUSED : WiFiScanStatus::BAD_REPLY;
        report.error = started.result;
        return report;
    }

    //  The driver's scan number is in 'detail'; a ring for an earlier scan, or one left from a driver since released,
    //      just goes round again.

    const uint64_t deadline_ms = started_ms + static_cast<uint64_t>(SCAN_WAIT.count());

    for (uint64_t now_ms = NowMs(); (scan_done.load(minstd::memory_order_acquire) != started.detail) && (channel.Server() != 0) && (now_ms < deadline_ms);
         now_ms = NowMs())
    {
        scan_doorbell.Wait(task::WaitReason::EVENT, microseconds((deadline_ms - now_ms) * 1000));
    }

    const WiFiRequest results_request = {WIFI_REQUEST_SCAN_RESULTS};
    WiFiScanResultsReply results = {};
    task::ChannelCall call;

    call.request = &results_request;
    call.request_length = sizeof(results_request);
    call.reply = &results;
    call.reply_capacity = sizeof(results);
    call.data_in = entries;
    call.data_in_capacity = capacity * sizeof(WiFiScanEntry);

    result = channel.Call(call, SCAN_CALL_TIMEOUT);

    report.elapsed_ms = NowMs() - started_ms;

    if (result != CHANNEL_SUCCESS)
    {
        report.status = WiFiScanStatus::CALL_FAILED;
        report.error = result;

        if (result == CHANNEL_TIMED_OUT)
        {
            RestartDriver(DriverId::WIFI);
        }

        return report;
    }

    if ((call.reply_length != sizeof(results)) || (results.count > capacity) || (results.count > WIFI_MAX_SCAN_ENTRIES) ||
        (call.data_in_length != results.count * sizeof(WiFiScanEntry)))
    {
        report.status = WiFiScanStatus::BAD_REPLY;
        return report;
    }

    if (results.result != WIFI_SUCCESS)
    {
        report.status = WiFiScanStatus::NOT_RUNNING;
        report.error = results.result;
        return report;
    }

    report.status = WiFiScanStatus::DONE;
    report.outcome = results.outcome;
    report.firmware_status = results.firmware_status;
    report.results = results.results;
    report.dropped = results.dropped;
    report.count = KeepValidScanEntries(entries, results.count);

    SortBySignal(entries, report.count);

    return report;
}

WiFiJoinReport WiFiJoin(const char *ssid, size_t ssid_length, const char *passphrase, size_t passphrase_length, uint32_t band)
{
    Forget();
    ReleaseWiFiDhcp();

    WiFiJoinReport report = Join(ssid, ssid_length, passphrase, passphrase_length, band, ANY_GENERATION);

    if (report.status != WiFiJoinStatus::JOINED)
    {
        return report;
    }

    {
        LockGuard guard(wanted_lock);

        wanted.wanted = true;
        wanted.ssid_length = ssid_length;
        memcpy(wanted.ssid, ssid, ssid_length);
        wanted.band = band;

        if (report.choice.security == WIFI_JOIN_WPA2_PSK)
        {
            wanted.passphrase_length = passphrase_length;
            memcpy(wanted.passphrase, passphrase, passphrase_length);
        }
    }

    //  A loss posted before the network was wanted scheduled nothing.

    if (GetLink().state != WIFI_LINK_UP)
    {
        ScheduleJoin(REJOIN_DELAY_MS);
        wifi_doorbell.Ring();
    }

    return report;
}

bool WiFiLeave()
{
    Forget();
    ReleaseWiFiDhcp();

    if (!FirmwareRunning())
    {
        return false;
    }

    LockGuard guard(join_lock);
    const WiFiRequest request = {WIFI_REQUEST_LEAVE};
    WiFiResultReply reply = {};
    size_t reply_length = 0;
    const int result = GetChannel(ChannelId::WIFI).Call(&request, sizeof(request), &reply, sizeof(reply), reply_length, LEAVE_TIMEOUT);

    if (result == CHANNEL_TIMED_OUT)
    {
        RestartDriver(DriverId::WIFI);
    }

    return (result == CHANNEL_SUCCESS) && (reply_length == sizeof(reply)) && (reply.result == WIFI_SUCCESS);
}

void SetWiFiPreferredBand(uint32_t band)
{
    LockGuard guard(wanted_lock);

    preferred_band = band;
}

uint32_t GetWiFiPreferredBand()
{
    LockGuard guard(wanted_lock);

    return preferred_band;
}

WiFiLinkStatus GetWiFiLinkStatus()
{
    WiFiLinkStatus link_status = {};

    {
        LockGuard guard(link_lock);

        link_status.state = link.state;
        link_status.cause = link.cause;
        link_status.changes = link_changes;
    }

    const int64_t until_join_ms = UntilJoinMs();
    LockGuard guard(wanted_lock);

    link_status.wanted = wanted.wanted;
    link_status.band = wanted.band;
    link_status.preferred_band = preferred_band;
    link_status.failures = wanted.failures;
    link_status.retry_in_ms = (until_join_ms > 0) ? static_cast<uint64_t>(until_join_ms) : 0;
    PrintableSsid(wanted.ssid, wanted.wanted ? wanted.ssid_length : 0, link_status.ssid);

    return link_status;
}

void JoinWiFiAtBoot()
{
    auto file = filesystems::OpenOnBootPartition(WIFI_CONFIG_PATH);

    if (file.Failed())
    {
        return;
    }

    auto size = file->Size();
    minstd::heap_buffer<uint8_t> chunk(__os_dynamic_heap_resource, WIFI_CONFIG_MAX_SIZE);
    char text[WIFI_CONFIG_MAX_SIZE];
    uint32_t total = 0;

    if (size.Failed() || (size.Value() > WIFI_CONFIG_MAX_SIZE) || (chunk.buffer_size() != WIFI_CONFIG_MAX_SIZE))
    {
        LogWarning("WiFi: %s is unreadable or over %u bytes: ignored\n", WIFI_CONFIG_PATH, static_cast<uint32_t>(WIFI_CONFIG_MAX_SIZE));
        file->Close();
        return;
    }

    //  Read() reports success for a short read too, so the length counts.

    while (total < size.Value())
    {
        chunk.clear();

        if ((file->Read(chunk) != filesystems::FilesystemResultCodes::SUCCESS) || (chunk.size() == 0))
        {
            break;
        }

        const uint32_t length = (chunk.size() < size.Value() - total) ? static_cast<uint32_t>(chunk.size()) : size.Value() - total;

        memcpy(text + total, chunk.data(), length);
        total += length;
    }

    file->Close();
    Wipe(chunk.data(), chunk.buffer_size());

    WiFiConfig config;
    const WiFiConfigResult result = ParseWiFiConfig(text, total, config);

    Wipe(text, sizeof(text));

    if (result != WiFiConfigResult::SUCCESS)
    {
        LogWarning("WiFi: %s line %u: %s: ignored\n", WIFI_CONFIG_PATH, config.line, ToString(result));
        Wipe(&config, sizeof(config));
        return;
    }

    char name[WIFI_SSID_LENGTH + 1];

    PrintableSsid(config.ssid, config.ssid_length, name);

    if (!WiFiPresent())
    {
        LogInfo("WiFi: %s names '%s', but this board has no WiFi chip\n", WIFI_CONFIG_PATH, name);
        Wipe(&config, sizeof(config));
        return;
    }

    SetWiFiCountry(config.country);
    SetWiFiPreferredBand(config.band);

    {
        LockGuard guard(wanted_lock);

        Wipe(&wanted, sizeof(wanted));
        wanted_generation++;
        wanted.wanted = true;
        wanted.ssid_length = config.ssid_length;
        memcpy(wanted.ssid, config.ssid, config.ssid_length);
        wanted.passphrase_length = config.passphrase_length;
        memcpy(wanted.passphrase, config.passphrase, config.passphrase_length);
    }

    Wipe(&config, sizeof(config));
    StartDriver(DriverId::WIFI);

    LogInfo("WiFi: starting, to join '%s' from %s\n", name, WIFI_CONFIG_PATH);
}

WiFiLoadStatus GetWiFiLoadStatus()
{
    LockGuard guard(status_lock);

    return status;
}

const char *ToString(WiFiLoadState state)
{
    switch (state)
    {
    case WiFiLoadState::IDLE:
        return "not loaded";
    case WiFiLoadState::LOADING:
        return "loading";
    case WiFiLoadState::RUNNING:
        return "running";
    case WiFiLoadState::FAILED:
        return "failed";
    case WiFiLoadState::NO_FIRMWARE:
        return "no firmware";
    }

    return "unknown";
}
