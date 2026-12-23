// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <string.h>

#include "../../userland/drivers/usb/usb_bot.cpp"

namespace
{
    //  A CSW for tag 0x11223344: residue 0x10, the given status.

    void MakeCsw(uint8_t (&bytes)[BOT_CSW_LENGTH], uint32_t tag, uint32_t residue, uint8_t status)
    {
        PutLittle32(&bytes[0], BOT_CSW_SIGNATURE);
        PutLittle32(&bytes[4], tag);
        PutLittle32(&bytes[8], residue);
        bytes[12] = status;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(BotCbwTests)
    {};

    TEST_GROUP(BotCswTests)
    {};

    TEST_GROUP(ScsiCommandTests)
    {};

    TEST_GROUP(ScsiReplyTests)
    {};
#pragma GCC diagnostic pop

    TEST(BotCbwTests, TheWrapperCarriesSignatureTagLengthDirectionLunAndCdb)
    {
        const BotCbw cbw = BuildBotCbw(ScsiRead10(0x11223344, 2, 0x01020304, 32, 512));

        CHECK_EQUAL(BOT_CBW_SIGNATURE, Little32(&cbw.bytes_[0]));
        CHECK_EQUAL(0x11223344U, Little32(&cbw.bytes_[4]));
        CHECK_EQUAL(32U * 512U, Little32(&cbw.bytes_[8]));
        CHECK_EQUAL(0x80, cbw.bytes_[12]);
        CHECK_EQUAL(2, cbw.bytes_[13]);
        CHECK_EQUAL(10, cbw.bytes_[14]);
        CHECK_EQUAL(0x28, cbw.bytes_[15]);

        //  The bytes past the CDB stay zero.

        for (uint32_t i = 15 + 10; i < BOT_CBW_LENGTH; i++)
        {
            CHECK_EQUAL(0, cbw.bytes_[i]);
        }
    }

    TEST(BotCbwTests, AnOutCommandClearsTheDirectionFlagAndAnOversizedCdbIsCapped)
    {
        CHECK_EQUAL(0, BuildBotCbw(ScsiWrite10(1, 0, 0, 1, 512)).bytes_[12]);
        CHECK_EQUAL(0, BuildBotCbw(ScsiTestUnitReady(1, 0)).bytes_[12]);

        BotCommand command = ScsiInquiry(1, 0x1F);

        command.cdb_length_ = 40;

        const BotCbw cbw = BuildBotCbw(command);

        CHECK_EQUAL(BOT_MAX_CDB_LENGTH, cbw.bytes_[14]);
        CHECK_EQUAL(0x0F, cbw.bytes_[13]);
    }

    TEST(BotCswTests, AMatchingCswGivesItsStatusAndResidue)
    {
        uint8_t bytes[BOT_CSW_LENGTH];

        for (uint8_t status = 0; status <= 2; status++)
        {
            MakeCsw(bytes, 0x11223344, 0x10, status);

            const BotCsw csw = CheckBotCsw(bytes, sizeof(bytes), 0x11223344, 512);

            CHECK_EQUAL(static_cast<uint32_t>(status), static_cast<uint32_t>(csw.status_));
            CHECK_EQUAL(0x10U, csw.residue_);
        }
    }

    TEST(BotCswTests, AShortWrongSignatureWrongTagUnknownStatusOrTooLargeResidueIsInvalid)
    {
        uint8_t bytes[BOT_CSW_LENGTH];

        MakeCsw(bytes, 7, 0, 0);
        CHECK_EQUAL(static_cast<uint32_t>(BotStatus::INVALID), static_cast<uint32_t>(CheckBotCsw(bytes, 12, 7, 0).status_));
        CHECK_EQUAL(static_cast<uint32_t>(BotStatus::INVALID), static_cast<uint32_t>(CheckBotCsw(bytes, sizeof(bytes), 8, 0).status_));

        bytes[0] = 0x56;
        CHECK_EQUAL(static_cast<uint32_t>(BotStatus::INVALID), static_cast<uint32_t>(CheckBotCsw(bytes, sizeof(bytes), 7, 0).status_));

        MakeCsw(bytes, 7, 0, 3);
        CHECK_EQUAL(static_cast<uint32_t>(BotStatus::INVALID), static_cast<uint32_t>(CheckBotCsw(bytes, sizeof(bytes), 7, 0).status_));

        MakeCsw(bytes, 7, 513, 0);
        CHECK_EQUAL(static_cast<uint32_t>(BotStatus::INVALID), static_cast<uint32_t>(CheckBotCsw(bytes, sizeof(bytes), 7, 512).status_));
        MakeCsw(bytes, 7, 512, 0);
        CHECK_EQUAL(static_cast<uint32_t>(BotStatus::PASSED), static_cast<uint32_t>(CheckBotCsw(bytes, sizeof(bytes), 7, 512).status_));
    }

    TEST(ScsiCommandTests, EachCommandHasItsOperationLengthAndDirection)
    {
        const BotCommand ready = ScsiTestUnitReady(1, 0);
        const BotCommand sense = ScsiRequestSense(2, 0);
        const BotCommand inquiry = ScsiInquiry(3, 0);
        const BotCommand capacity = ScsiReadCapacity10(4, 0);

        CHECK_EQUAL(0x00, ready.cdb_[0]);
        CHECK_EQUAL(6, ready.cdb_length_);
        CHECK_EQUAL(0U, ready.data_length_);

        CHECK_EQUAL(0x03, sense.cdb_[0]);
        CHECK_EQUAL(SCSI_SENSE_LENGTH, sense.cdb_[4]);
        CHECK_EQUAL(static_cast<uint32_t>(SCSI_SENSE_LENGTH), sense.data_length_);
        CHECK_TRUE(sense.data_in_);

        CHECK_EQUAL(0x12, inquiry.cdb_[0]);
        CHECK_EQUAL(SCSI_INQUIRY_LENGTH, inquiry.cdb_[4]);
        CHECK_TRUE(inquiry.data_in_);

        CHECK_EQUAL(0x25, capacity.cdb_[0]);
        CHECK_EQUAL(10, capacity.cdb_length_);
        CHECK_EQUAL(static_cast<uint32_t>(SCSI_READ_CAPACITY_LENGTH), capacity.data_length_);
    }

    TEST(ScsiCommandTests, ReadAndWriteCarryTheLbaAndBlockCountBigEndian)
    {
        const BotCommand read = ScsiRead10(1, 0, 0xA1B2C3D4, 0x0102, 512);
        const BotCommand write = ScsiWrite10(1, 0, 100, 4, 512);

        CHECK_EQUAL(0x28, read.cdb_[0]);
        CHECK_EQUAL(0xA1, read.cdb_[2]);
        CHECK_EQUAL(0xB2, read.cdb_[3]);
        CHECK_EQUAL(0xC3, read.cdb_[4]);
        CHECK_EQUAL(0xD4, read.cdb_[5]);
        CHECK_EQUAL(0x01, read.cdb_[7]);
        CHECK_EQUAL(0x02, read.cdb_[8]);
        CHECK_EQUAL(0x0102U * 512U, read.data_length_);
        CHECK_TRUE(read.data_in_);

        CHECK_EQUAL(0x2A, write.cdb_[0]);
        CHECK_EQUAL(100, write.cdb_[5]);
        CHECK_EQUAL(4, write.cdb_[8]);
        CHECK_EQUAL(2048U, write.data_length_);
        CHECK_FALSE(write.data_in_);
    }

    TEST(ScsiReplyTests, CapacityIsTheLastLbaPlusOneAndTheBlockSize)
    {
        constexpr uint8_t sixteen_megabytes[] = {0x00, 0x00, 0x7F, 0xFF, 0x00, 0x00, 0x02, 0x00};

        const ScsiCapacity capacity = ParseScsiCapacity(sixteen_megabytes, sizeof(sixteen_megabytes));

        CHECK_TRUE(capacity.valid_);
        CHECK_EQUAL(32768U, capacity.blocks_);
        CHECK_EQUAL(512U, capacity.block_size_);
    }

    TEST(ScsiReplyTests, AShortReplyOrImplausibleCapacityIsNotValid)
    {
        constexpr uint8_t too_large[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x02, 0x00};
        constexpr uint8_t no_block_size[] = {0x00, 0x00, 0x7F, 0xFF, 0x00, 0x00, 0x00, 0x00};
        constexpr uint8_t huge_blocks[] = {0x00, 0x00, 0x7F, 0xFF, 0x00, 0x00, 0x20, 0x00};

        CHECK_FALSE(ParseScsiCapacity(too_large, sizeof(too_large)).valid_);
        CHECK_FALSE(ParseScsiCapacity(no_block_size, sizeof(no_block_size)).valid_);
        CHECK_FALSE(ParseScsiCapacity(huge_blocks, sizeof(huge_blocks)).valid_);
        CHECK_FALSE(ParseScsiCapacity(too_large, 7).valid_);
    }

    TEST(ScsiReplyTests, FixedFormatSenseGivesKeyAscAndAscq)
    {
        uint8_t bytes[SCSI_SENSE_LENGTH] = {0xF0, 0, 0x06, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0x28, 0x00};

        ScsiSense sense = ParseScsiSense(bytes, sizeof(bytes));

        CHECK_TRUE(sense.valid_);
        CHECK_EQUAL(0x06, sense.key_);
        CHECK_EQUAL(0x28, sense.asc_);
        CHECK_EQUAL(0x00, sense.ascq_);

        bytes[0] = 0x71;
        CHECK_TRUE(ParseScsiSense(bytes, sizeof(bytes)).valid_);

        bytes[0] = 0x72; //  descriptor format: not parsed
        CHECK_FALSE(ParseScsiSense(bytes, sizeof(bytes)).valid_);

        bytes[0] = 0x70;
        CHECK_FALSE(ParseScsiSense(bytes, 13).valid_);
    }
}
