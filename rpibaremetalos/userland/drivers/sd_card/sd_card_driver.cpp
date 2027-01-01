// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The SD card driver: serves the sd-card channel (sd_card.h) with the board's SD controller, by PIO (sd_host.h).
//
//  It brings the card up before it opens the channel, so the kernel's calls wait until the card is ready.  A driver
//      killed mid-transfer leaves the card in its data state; its successor resets the controller and the card.

#include "sd_card.h"
#include "sd_host.h"
#include "sdhci.h"
#include "start_information.h"
#include "system_calls.h"
#include "user_statistics.h"

namespace
{
    //  Since this process started.  The times are from a request's arrival to its reply.

    USER_COUNTER_STATISTIC(reads, USER_STATISTIC_PUBLIC, 1, "emmc", "reads", "Read requests completed", 0);
    USER_COUNTER_STATISTIC(writes, USER_STATISTIC_PUBLIC, 2, "emmc", "writes", "Write requests completed", 0);
    USER_COUNTER_STATISTIC(blocks_read, USER_STATISTIC_PUBLIC, 3, "emmc", "blocks_read", "Blocks read by completed requests", 0);
    USER_COUNTER_STATISTIC(blocks_written, USER_STATISTIC_PUBLIC, 4, "emmc", "blocks_written", "Blocks written by completed requests", 0);
    USER_COUNTER_STATISTIC(io_failures, USER_STATISTIC_PUBLIC, SD_CARD_IO_FAILURES_STATISTIC, "emmc", "io_failures", "Read or write requests that failed", 0);
    USER_TIMESTAMP_STATISTIC(last_io_failure, USER_STATISTIC_PUBLIC, 6, "emmc", "last_io_failure", "Tick of the most recent failed request");
    USER_COUNTER_STATISTIC(command_retries, USER_STATISTIC_PUBLIC, 7, "emmc", "command_retries", "Data commands issued again after an error", 0);
    USER_COUNTER_STATISTIC(io_time_us, USER_STATISTIC_PUBLIC, 8, "emmc", "io_time_us", "Microseconds spent on requests", 0);
    USER_GAUGE_STATISTIC(max_io_time_us, USER_STATISTIC_PUBLIC, 9, "emmc", "max_io_time_us", "Longest request, in microseconds", 0);
    USER_COUNTER_STATISTIC(card_resets, USER_STATISTIC_PUBLIC, 10, "emmc", "card_resets", "Attempts to reset the card and bring it up", 0);
    USER_COUNTER_STATISTIC(transfer_aborts, USER_STATISTIC_PUBLIC, 11, "emmc", "transfer_aborts", "Data commands abandoned, resetting the lines", 0);
    USER_GAUGE_STATISTIC(bus_clock_khz, USER_STATISTIC_PUBLIC, 12, "emmc", "bus_clock_khz", "The card's clock: about 50000 at high speed", 0);

    constexpr uint32_t CMD_SEND_CID = CMD_INDEX(2) | CMD_RESPONSE_136 | CMD_CRC;
    constexpr uint32_t CMD_APP_SET_BUS_WIDTH = CMD_INDEX(6) | CMD_RESPONSE_48 | CMD_CRC;
    constexpr uint32_t CMD_IO_SET_OP_COND = CMD_INDEX(5) | CMD_RESPONSE_136;
    constexpr uint32_t CMD_SEND_IF_COND = CMD_INDEX(8) | CMD_RESPONSE_48 | CMD_CRC;
    constexpr uint32_t CMD_STOP_TRANSMISSION = CMD_INDEX(12) | CMD_RESPONSE_48_BUSY | CMD_CRC | CMD_ABORT;
    constexpr uint32_t CMD_SET_BLOCK_LEN = CMD_INDEX(16) | CMD_RESPONSE_48 | CMD_CRC;
    constexpr uint32_t CMD_READ_BLOCK = CMD_INDEX(17) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA | CMD_READ;
    constexpr uint32_t CMD_READ_MULTIPLE =
        CMD_INDEX(18) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA | CMD_READ | CMD_BLOCK_COUNT | CMD_AUTO_CMD12 | CMD_MULTI_BLOCK;
    constexpr uint32_t CMD_WRITE_BLOCK = CMD_INDEX(24) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA;
    constexpr uint32_t CMD_WRITE_MULTIPLE =
        CMD_INDEX(25) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA | CMD_BLOCK_COUNT | CMD_AUTO_CMD12 | CMD_MULTI_BLOCK;
    constexpr uint32_t CMD_APP_OCR_CHECK = CMD_INDEX(41) | CMD_RESPONSE_48;
    constexpr uint32_t CMD_APP_SEND_SCR = CMD_INDEX(51) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA | CMD_READ;
    constexpr uint32_t CMD_APP = CMD_INDEX(55) | CMD_RESPONSE_48 | CMD_CRC;
    constexpr uint32_t CMD_SWITCH_FUNCTION = CMD_INDEX(6) | CMD_RESPONSE_48 | CMD_CRC | CMD_DATA | CMD_READ;
    constexpr uint32_t CMD_SEND_STATUS = CMD_INDEX(13) | CMD_RESPONSE_48 | CMD_CRC;

    //  The SCR arrives most significant byte first, so its SD_BUS_WIDTHS bit for four lines (SCR bit 50) is bit 10 of
    //      scr[0], and its SD_SPEC (bits 59-56) is scr[0]'s low nibble: 1 or more for a card from SD 1.10 on, which
    //      has CMD6.

    constexpr uint32_t SCR_SIZE = 8;
    constexpr uint32_t SCR_FOUR_DATA_LINES = 1u << 10;
    constexpr uint32_t SCR_SPEC_MASK = 0xF;
    constexpr uint32_t SCR_SPEC_HAS_SWITCH = 1;
    constexpr uint32_t BUS_WIDTH_FOUR = 2;

    //  CMD6 for function group 1 (the access mode) function 1 (high speed), every other group unchanged: first in
    //      check mode, as the SD specification's sequence has it, then in switch mode.  Its 64-byte status arrives most
    //      significant byte first; group 1's result is the low nibble of byte 16: 1 when the card can switch or has.

    constexpr uint32_t CHECK_HIGH_SPEED = 0x00FFFFF1;
    constexpr uint32_t SWITCH_TO_HIGH_SPEED = 0x80FFFFF1;
    constexpr uint32_t QUERY_FUNCTIONS = 0x00FFFFFF; //  check mode, nothing asked: group 1 reads the current function
    constexpr uint32_t FUNCTION_UNKNOWN = 0xFF;
    constexpr uint32_t SWITCH_STATUS_SIZE = 64;
    constexpr uint32_t SWITCH_STATUS_GROUP1 = 16;
    constexpr uint32_t SWITCH_GROUP1_HIGH_SPEED = 1;
    constexpr uint32_t SWITCH_STATUS_SHOWN = 18; //  maximum current, each group's functions and selection, the version

    //  R1, the card's status: ready for data and in its transfer state means the last write is stored.  The errors are
    //      BLOCK_LEN_ERROR, WP_VIOLATION, CARD_ECC_FAILED, CC_ERROR and ERROR.

    constexpr uint32_t R1_STATE_AND_READY = 0x00001F00;
    constexpr uint32_t R1_TRANSFER_READY = 0x00000900;
    constexpr uint32_t R1_WRITE_ERRORS = 0x24380000;
    constexpr uint32_t WRITE_BUSY_POLLS = 2000;
    constexpr uint32_t WRITE_BUSY_SPINS = 50; //  the polls before the driver sleeps between them
    constexpr uint64_t WRITE_BUSY_SLEEP_US = 500;

    constexpr int CARD_RESET_ATTEMPTS = 10;
    constexpr int DATA_COMMAND_ATTEMPTS = 3;

    constexpr int OK = SDHCI_OK;
    constexpr int FAILED = SDHCI_FAILED;
    constexpr int ERROR_WITH_FLAGS = SDHCI_ERROR_WITH_FLAGS;

    //  The card on 'host': its bring-up, the switch to high speed, and its block reads and writes.

    class SdCard final : private SdhciTransferAborter
    {
    private:
        typedef uint32_t SwitchStatus[SWITCH_STATUS_SIZE / 4];

    public:
        SdCard(SdHost &host, bool high_speed_allowed)
            : host_(host),
              high_speed_allowed_(high_speed_allowed)
        {
            host_.SetTransferAborter(this);
        }

        //  Resets the controller and the card, up to CARD_RESET_ATTEMPTS times.

        int Initialize();

        //  A read or write of 'count' blocks.  When every attempt fails the card is reset and the command tried again,
        //      at default speed from then on.  If that fails too, the next command resets the card first.

        int DataCommand(bool write, uint32_t *buffer, uint32_t block, uint32_t count);

        //  Why an allowed high speed wasn't taken, or null.

        const char *SpeedNote() const
        {
            return speed_note_;
        }

        uint32_t BusClockKhz() const
        {
            return host_.ClockHz(high_speed_ ? SDHCI_CLOCK_HIGH_SPEED_HZ : SDHCI_CLOCK_DEFAULT_SPEED_HZ) / 1000;
        }

        uint32_t TransferAborts() const
        {
            return host_.TransferAborts();
        }

    private:
        SdHost &host_;

        bool sdhc_ = false;
        uint32_t relative_card_address_ = 0;
        uint32_t scr_[SCR_SIZE / 4] = {};

        bool high_speed_allowed_; //  the kernel's word, until high speed fails a command
        bool high_speed_ = false;
        bool needs_reset_ = false;
        const char *speed_note_ = nullptr;
        char speed_note_text_[320] = {};

        int IssueCommand(uint32_t command, uint32_t argument, uint32_t timeout_ms)
        {
            return host_.IssueCommand(command, argument, timeout_ms);
        }

        int AppCommand(uint32_t command, uint32_t argument);
        int AppCommand(uint32_t command, uint32_t argument, const SdhciData &data);
        bool IsV2Card();
        int IsUsableCard();
        int CheckOperatingConditions();
        int ProbeSdhc(bool v2_card);
        int ReadRelativeCardAddress();
        int SelectCard();
        int ReadConfiguration();
        int UseFourDataLines();
        int SwitchFunction(uint32_t argument, SwitchStatus &status, uint32_t &function);
        uint32_t CurrentFunction(uint32_t &status_r1);
        int UseHighSpeed();
        int ResetCard();
        bool WriteStored();
        int TryDataCommand(bool write, uint32_t *buffer, uint32_t block, uint32_t count);
        const char *CheckNote(const SwitchStatus &check);
        const char *SwitchNote(const SwitchStatus &check, const SwitchStatus &switched, uint32_t switch_r1, uint32_t status_r1,
                               uint32_t current);

        //  Auto CMD12 follows only the last block, so a multi-block transfer cut short leaves the card in its data
        //      state, where it rejects the next read or write: stop it explicitly.  A single-block write cut short leaves
        //      it waiting for the rest of the block, with the same result.

        void AbortTransfer(uint32_t command) override
        {
            if (((command & CMD_MULTI_BLOCK) != 0) || ((command & CMD_READ) == 0))
            {
                IssueCommand(CMD_STOP_TRANSMISSION, 0, 500);
                host_.ResetCommandAndDataLines();
            }
        }
    };

    int SdCard::AppCommand(uint32_t command, uint32_t argument)
    {
        const int result = IssueCommand(CMD_APP, relative_card_address_ << 16, 2000);

        return (result != OK) ? result : IssueCommand(command, argument, 2000);
    }

    int SdCard::AppCommand(uint32_t command, uint32_t argument, const SdhciData &data)
    {
        const int result = IssueCommand(CMD_APP, relative_card_address_ << 16, 2000);

        return (result != OK) ? result : host_.IssueCommand(command, argument, 2000, data);
    }

    bool SdCard::IsV2Card()
    {
        const int result = IssueCommand(CMD_SEND_IF_COND, 0x1AA, 200);

        if (result == OK)
        {
            return (host_.Response(0) & 0xFFF) == 0x1AA;
        }

        if ((result == ERROR_WITH_FLAGS) && ((host_.ErrorFlags() & INT_COMMAND_TIMEOUT) != 0))
        {
            host_.RecoverFromCommandTimeout();
        }

        return false;
    }

    int SdCard::IsUsableCard()
    {
        const int result = IssueCommand(CMD_IO_SET_OP_COND, 0, 1000);

        if (result != ERROR_WITH_FLAGS)
        {
            return OK;
        }

        if ((host_.ErrorFlags() & INT_COMMAND_TIMEOUT) != 0)
        {
            return host_.RecoverFromCommandTimeout();
        }

        return FAILED;
    }

    int SdCard::CheckOperatingConditions()
    {
        for (int i = 0; i < 5; i++)
        {
            if (AppCommand(CMD_APP_OCR_CHECK, 0) != OK)
            {
                return FAILED;
            }
        }

        return OK;
    }

    int SdCard::ProbeSdhc(bool v2_card)
    {
        for (int attempt = 0; attempt < 1000; attempt++)
        {
            if (AppCommand(CMD_APP_OCR_CHECK, 0x00FF8000 | (v2_card ? (1u << 30) : 0)) != OK)
            {
                return FAILED;
            }

            if ((host_.Response(0) >> 31) & 1)
            {
                sdhc_ = ((host_.Response(0) >> 30) & 1) != 0;
                return OK;
            }

            SdHost::SleepMs(500);
        }

        return FAILED;
    }

    int SdCard::ReadRelativeCardAddress()
    {
        if ((IssueCommand(CMD_SEND_CID, 0, 2000) != OK) || (IssueCommand(CMD_SEND_RELATIVE_ADDR, 0, 2000) != OK))
        {
            return FAILED;
        }

        relative_card_address_ = (host_.Response(0) >> 16) & 0xFFFF;

        return ((host_.Response(0) >> 8) & 1) ? OK : FAILED;
    }

    int SdCard::SelectCard()
    {
        if (IssueCommand(CMD_SELECT_CARD, relative_card_address_ << 16, 2000) != OK)
        {
            return FAILED;
        }

        const uint32_t status = (host_.Response(0) >> 9) & 0xF;

        return ((status == 3) || (status == 4)) ? OK : FAILED;
    }

    int SdCard::ReadConfiguration()
    {
        if (!sdhc_ && (IssueCommand(CMD_SET_BLOCK_LEN, SD_CARD_BLOCK_SIZE, 2000) != OK))
        {
            return FAILED;
        }

        return AppCommand(CMD_APP_SEND_SCR, 0, SdhciData{scr_, SCR_SIZE, 1});
    }

    //  A card that can't take four data lines stays on one.  The card interrupt is masked first: in 4-bit mode DAT1
    //      also carries it, and nothing here uses it.

    int SdCard::UseFourDataLines()
    {
        if ((scr_[0] & SCR_FOUR_DATA_LINES) == 0)
        {
            return OK;
        }

        host_.MaskCardInterrupt();

        if (AppCommand(CMD_APP_SET_BUS_WIDTH, BUS_WIDTH_FOUR) != OK)
        {
            return FAILED;
        }

        host_.UseFourDataLines();

        return OK;
    }

    //  A note on a refused switch shows the start of each CMD6 status, the R1 of the switch and of the CMD13 after it
    //      (where SWITCH_ERROR, bit 7, appears), the function the card then reports and the host's Host Control 2, so
    //      a log tells why the card declined, or that the host signals at another voltage.

    char *AppendText(char *next, const char *text)
    {
        while (*text != 0)
        {
            *next++ = *text++;
        }

        return next;
    }

    char *AppendHex(char *next, uint32_t value, int digits)
    {
        static const char hex[] = "0123456789abcdef";

        for (int shift = 4 * (digits - 1); shift >= 0; shift -= 4)
        {
            *next++ = hex[(value >> shift) & 0xF];
        }

        return next;
    }

    char *AppendStatus(char *next, const char *label, const uint32_t *status)
    {
        next = AppendText(next, label);

        for (uint32_t index = 0; index < SWITCH_STATUS_SHOWN; index++)
        {
            *next++ = ' ';
            next = AppendHex(next, reinterpret_cast<const uint8_t *>(status)[index], 2);
        }

        return next;
    }

    const char *SdCard::CheckNote(const SwitchStatus &check)
    {
        char *next = AppendText(speed_note_text_, "sd-card driver: default speed: the card can't switch to high speed");

        next = AppendStatus(next, "; check", check);
        *next++ = '\n';
        *next = 0;

        return speed_note_text_;
    }

    const char *SdCard::SwitchNote(const SwitchStatus &check, const SwitchStatus &switched, uint32_t switch_r1, uint32_t status_r1,
                                   uint32_t current)
    {
        char *next = AppendText(speed_note_text_, "sd-card driver: default speed: the card refused high speed");

        next = AppendStatus(next, "; check", check);
        next = AppendStatus(next, ", switch", switched);
        next = AppendText(next, ", R1 ");
        next = AppendHex(next, switch_r1, 8);
        next = AppendText(next, " then ");
        next = AppendHex(next, status_r1, 8);
        next = AppendText(next, ", now function ");
        next = AppendHex(next, current, 2);
        next = AppendText(next, ", ");
        next = host_.DescribeRegisters(next);
        *next++ = '\n';
        *next = 0;

        return speed_note_text_;
    }

    //  OK when CMD6 completed, with group 1's result in 'function'.

    int SdCard::SwitchFunction(uint32_t argument, SwitchStatus &status, uint32_t &function)
    {
        if (host_.IssueCommand(CMD_SWITCH_FUNCTION, argument, 2000, SdhciData{status, SWITCH_STATUS_SIZE, 1}) != OK)
        {
            host_.ResetCommandAndDataLines();
            return FAILED;
        }

        function = reinterpret_cast<const uint8_t *>(status)[SWITCH_STATUS_GROUP1] & 0xF;

        return OK;
    }

    //  Group 1's function now, by a CMD6 query that asks for no change, after a CMD13 whose R1 shows any SWITCH_ERROR.

    uint32_t SdCard::CurrentFunction(uint32_t &status_r1)
    {
        SwitchStatus status;
        uint32_t function;

        status_r1 = (IssueCommand(CMD_SEND_STATUS, relative_card_address_ << 16, 500) == OK) ? host_.Response(0) : 0xFFFFFFFF;

        return (SwitchFunction(QUERY_FUNCTIONS, status, function) == OK) ? function : FUNCTION_UNKNOWN;
    }

    //  High speed if allowed and the card takes it; default speed, still OK, if the card refuses or predates CMD6.
    //      FAILED only when the host can't follow a card that switched.

    int SdCard::UseHighSpeed()
    {
        SwitchStatus check;
        SwitchStatus switched;
        uint32_t function;

        high_speed_ = false;
        speed_note_ = nullptr;

        if (!high_speed_allowed_)
        {
            return OK;
        }

        if ((scr_[0] & SCR_SPEC_MASK) < SCR_SPEC_HAS_SWITCH)
        {
            speed_note_ = "sd-card driver: default speed: the card predates CMD6 and high speed\n";
            return OK;
        }

        if (SwitchFunction(CHECK_HIGH_SPEED, check, function) != OK)
        {
            speed_note_ = "sd-card driver: default speed: CMD6, the check for high speed, failed\n";
            return OK;
        }

        if (function != SWITCH_GROUP1_HIGH_SPEED)
        {
            speed_note_ = CheckNote(check);
            return OK;
        }

        if (SwitchFunction(SWITCH_TO_HIGH_SPEED, switched, function) != OK)
        {
            speed_note_ = "sd-card driver: default speed: CMD6, the switch to high speed, failed\n";
            return OK;
        }

        //  Some cards' switch status shows the function from before the switch (the same card read 0 on a Pi 4 and 1
        //      on a Pi 5), so a status without high speed is settled by asking the card where it is now.

        if (function != SWITCH_GROUP1_HIGH_SPEED)
        {
            const uint32_t switch_r1 = host_.Response(0);
            uint32_t status_r1;
            const uint32_t current = CurrentFunction(status_r1);

            if (current != SWITCH_GROUP1_HIGH_SPEED)
            {
                speed_note_ = SwitchNote(check, switched, switch_r1, status_r1, current);
                return OK;
            }
        }

        if (host_.UseHighSpeed() != OK)
        {
            return FAILED;
        }

        high_speed_ = true;

        return OK;
    }

    int SdCard::ResetCard()
    {
        host_.UseSdCardSlot();

        if (host_.Reset() != OK)
        {
            return FAILED;
        }

        SdHost::SleepMs(203);

        relative_card_address_ = 0;

        if (IssueCommand(CMD_GO_IDLE, 0, 2000) != OK)
        {
            return FAILED;
        }

        const bool v2_card = IsV2Card();

        if ((IsUsableCard() != OK) || (CheckOperatingConditions() != OK) || (ProbeSdhc(v2_card) != OK) ||
            (host_.SwitchClockRate(SDHCI_CLOCK_DEFAULT_SPEED_HZ) != OK) || (ReadRelativeCardAddress() != OK) ||
            (SelectCard() != OK) || (ReadConfiguration() != OK) || (UseFourDataLines() != OK) || (UseHighSpeed() != OK))
        {
            return FAILED;
        }

        host_.ClearInterruptFlags();

        return OK;
    }

    int SdCard::Initialize()
    {
        for (int attempt = 0; attempt < CARD_RESET_ATTEMPTS; attempt++)
        {
            UserCounterIncrement(&card_resets, 1);

            if (ResetCard() == OK)
            {
                return OK;
            }

            SdHost::SleepMs(100);
        }

        return FAILED;
    }

    //  Waits for the card to finish programming a write, and asks whether it did.

    bool SdCard::WriteStored()
    {
        uint32_t status = 0;

        for (uint32_t poll = 0; poll < WRITE_BUSY_POLLS; poll++)
        {
            if (IssueCommand(CMD_SEND_STATUS, relative_card_address_ << 16, 500) != OK)
            {
                status = 0xFFFFFFFF;
                break;
            }

            status = host_.Response(0);

            if ((status & R1_WRITE_ERRORS) != 0)
            {
                break;
            }

            if ((status & R1_STATE_AND_READY) == R1_TRANSFER_READY)
            {
                return true;
            }

            if (poll >= WRITE_BUSY_SPINS)
            {
                sc_Sleep(WRITE_BUSY_SLEEP_US);
            }
        }

        //  All ones when the card didn't answer.

        if (!needs_reset_)
        {
            char line[80];
            char *next = AppendHex(AppendText(line, "sd-card driver: a write isn't stored: card status "), status, 8);

            *next++ = '\n';
            *next = 0;
            sc_Write(line);
        }

        return false;
    }

    int SdCard::TryDataCommand(bool write, uint32_t *buffer, uint32_t block, uint32_t count)
    {
        uint32_t command;

        if (write)
        {
            command = (count > 1) ? CMD_WRITE_MULTIPLE : CMD_WRITE_BLOCK;
        }
        else
        {
            command = (count > 1) ? CMD_READ_MULTIPLE : CMD_READ_BLOCK;
        }

        const uint32_t address = sdhc_ ? block : block * SD_CARD_BLOCK_SIZE;

        for (int attempt = 0; attempt < DATA_COMMAND_ATTEMPTS; attempt++)
        {
            if (attempt > 0)
            {
                UserCounterIncrement(&command_retries, 1);
            }

            if ((host_.IssueCommand(command, address, 5000, SdhciData{buffer, SD_CARD_BLOCK_SIZE, count}) == OK) &&
                (!write || WriteStored()))
            {
                return SD_CARD_SUCCESS;
            }
        }

        return SD_CARD_IO_FAILED;
    }

    int SdCard::DataCommand(bool write, uint32_t *buffer, uint32_t block, uint32_t count)
    {
        if (needs_reset_)
        {
            UserCounterIncrement(&card_resets, 1);

            if (ResetCard() != OK)
            {
                return SD_CARD_IO_FAILED;
            }
        }

        int result = TryDataCommand(write, buffer, block, count);

        if (result != SD_CARD_SUCCESS)
        {
            if (!needs_reset_)
            {
                sc_Write(high_speed_ ? "sd-card driver: a command failed at high speed; resetting the card to default speed\n"
                                     : "sd-card driver: a command failed; resetting the card\n");
            }

            high_speed_allowed_ = false;

            if (Initialize() == OK)
            {
                result = TryDataCommand(write, buffer, block, count);
            }
        }

        needs_reset_ = (result != SD_CARD_SUCCESS);

        return result;
    }

    uint64_t Ticks()
    {
        uint64_t ticks;

        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(ticks));

        return ticks;
    }

    void Record(const SdCard &card, bool write, uint32_t blocks, bool succeeded, uint64_t ticks)
    {
        uint64_t ticks_per_second;

        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(ticks_per_second));

        const int64_t elapsed_us = static_cast<int64_t>((ticks * 1000000) / ticks_per_second);

        UserCounterIncrement(&io_time_us, elapsed_us);

        if (elapsed_us > UserStatisticGet(&max_io_time_us))
        {
            UserGaugeSet(&max_io_time_us, elapsed_us);
        }

        UserGaugeSet(&bus_clock_khz, card.BusClockKhz());
        UserGaugeSet(&transfer_aborts, card.TransferAborts());

        if (!succeeded)
        {
            UserCounterIncrement(&io_failures, 1);
            UserTimestampStamp(&last_io_failure);
            return;
        }

        UserCounterIncrement(write ? &writes : &reads, 1);
        UserCounterIncrement(write ? &blocks_written : &blocks_read, blocks);
    }

    int Serve(SdCard &card, uint64_t page, uint32_t length, uint64_t data_length, uint32_t &transferred)
    {
        const volatile SDCardRequest *request = reinterpret_cast<const volatile SDCardRequest *>(page + CHANNEL_REQUEST_OFFSET);

        transferred = 0;

        if (length < sizeof(SDCardRequest))
        {
            return SD_CARD_BAD_REQUEST;
        }

        const uint32_t operation = request->operation;
        const uint32_t block = request->block;
        const uint32_t count = request->count;

        const bool write = (operation == SD_CARD_WRITE);

        if (((operation != SD_CARD_READ) && !write) || (count == 0) || (count > SD_CARD_MAX_BLOCKS) || (block + count < block) ||
            (write && (data_length != static_cast<uint64_t>(count) * SD_CARD_BLOCK_SIZE)))
        {
            return SD_CARD_BAD_REQUEST;
        }

        const uint64_t started = Ticks();
        const int result = card.DataCommand(write, reinterpret_cast<uint32_t *>(page + CHANNEL_DATA_OFFSET), block, count);

        Record(card, write, count, result == SD_CARD_SUCCESS, Ticks() - started);

        if (result == SD_CARD_SUCCESS)
        {
            transferred = count;
        }

        return result;
    }
} // namespace

extern "C" int main(const StartInformation *start)
{
    const uint64_t arg = start->argument_;

    uint32_t device;
    uint32_t channel;
    uint64_t page;
    uint64_t data_size;
    uint64_t registers;

    if (SD_CARD_ARGUMENT_CLOCK_HZ(arg) == 0)
    {
        sc_Write("sd-card driver: no controller clock rate\n");
        return 1;
    }

    if (sc_ProgramTakeOver() != PROGRAM_SUCCESS)
    {
        sc_Write("sd-card driver: it could not take over\n");
        return 1;
    }

    if (sc_DeviceOpen(DEVICE_NAME_SD_CARD, &device, &registers) != DEVICE_SUCCESS)
    {
        sc_Write("sd-card driver: the SD controller did not open\n");
        return 1;
    }

    SdHost *host = SdHost::Create(SD_CARD_ARGUMENT_CONTROLLER(arg), device, registers, SD_CARD_ARGUMENT_CLOCK_HZ(arg));

    if (host == nullptr)
    {
        sc_Write("sd-card driver: an unknown SD controller\n");
        return 1;
    }

    sc_Write((SD_CARD_ARGUMENT_CONTROLLER(arg) == SD_CARD_CONTROLLER_BCM2835_SDHOST)
                 ? "sd-card driver: the card is on SDHOST\n"
                 : "sd-card driver: the card is on SDHCI\n");

    static SdCard card(*host, SD_CARD_ARGUMENT_HIGH_SPEED(arg));

    if (card.Initialize() != OK)
    {
        sc_Write("sd-card driver: the SD card did not initialize\n");
        return 1;
    }

    if (card.SpeedNote() != nullptr)
    {
        sc_Write(card.SpeedNote());
    }

    if ((sc_ChannelOpen(CHANNEL_NAME_SD_CARD, &channel, &page, &data_size) != CHANNEL_SUCCESS) || (data_size < SD_CARD_DATA_SIZE))
    {
        sc_Write("sd-card driver: the sd-card channel did not open\n");
        return 1;
    }

    volatile SDCardReply *reply = reinterpret_cast<volatile SDCardReply *>(page + CHANNEL_REPLY_OFFSET);

    for (;;)
    {
        uint64_t data_length = 0;

        const int length = sc_ChannelReceive(channel, CHANNEL_WAIT_FOREVER, &data_length);

        if (length == CHANNEL_EVENT)
        {
            continue;
        }

        //  Its last command is complete, and its successor resets the controller and the card.

        if (length == CHANNEL_QUIESCE)
        {
            sc_ProgramHandOver();
            continue;
        }

        if (length < 0)
        {
            sc_Write("sd-card driver: a receive failed\n");
            return 1;
        }

        uint32_t transferred = 0;
        const int result = Serve(card, page, static_cast<uint32_t>(length), data_length, transferred);
        const volatile SDCardRequest *request = reinterpret_cast<const volatile SDCardRequest *>(page + CHANNEL_REQUEST_OFFSET);
        const bool read = (result == SD_CARD_SUCCESS) && (request->operation == SD_CARD_READ);

        reply->result = result;
        reply->blocks = transferred;

        sc_ChannelReply(channel, sizeof(SDCardReply), read ? static_cast<uint64_t>(transferred) * SD_CARD_BLOCK_SIZE : 0);
    }
}
