// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The WiFi driver's framing, control protocol and NVRAM processing are pure C in the user tree; they compile here
//      as they are.

#include "../../userland/drivers/wifi/bcdc.c"
#include "../../userland/drivers/wifi/nvram.c"
#include "../../userland/drivers/wifi/sdpcm.c"

#include <string.h>

namespace
{
    uint64_t random_state = 0x2545F4914F6CDD1DULL;

    uint32_t NextRandom()
    {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 7;
        random_state ^= random_state << 17;

        return static_cast<uint32_t>(random_state);
    }

    uint32_t Little32(const uint8_t *at)
    {
        return static_cast<uint32_t>(at[0]) | (static_cast<uint32_t>(at[1]) << 8) | (static_cast<uint32_t>(at[2]) << 16) |
               (static_cast<uint32_t>(at[3]) << 24);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(SdpcmFrameTests)
    {
        uint8_t frame[4096];
        SdpcmHeader header;
    };
#pragma GCC diagnostic pop

    TEST(SdpcmFrameTests, WrittenHeadersParseBack)
    {
        memset(frame, 0xAA, sizeof(frame));

        const uint32_t sent = SdpcmWriteFrame(frame, 20, 7, SDPCM_CHANNEL_CONTROL);

        CHECK_EQUAL(32, sent);
        CHECK_EQUAL(SDPCM_OK, SdpcmParseHeader(frame, 2048, &header));
        CHECK_EQUAL(32, header.length);
        CHECK_EQUAL(7, header.sequence);
        CHECK_EQUAL(SDPCM_CHANNEL_CONTROL, header.channel);
        CHECK_EQUAL(SDPCM_HEADER_SIZE, header.data_offset);
        CHECK_EQUAL(0xAA, frame[32]); //  a word-long frame has no padding, and nothing past it is touched
        CHECK_EQUAL(32, Little32(frame) & 0xFFFF);
        CHECK_EQUAL(0xFFFF & ~32u, Little32(frame) >> 16);

        uint32_t offset = 0;
        uint32_t length = 0;

        CHECK_EQUAL(SDPCM_OK, SdpcmPayload(&header, &offset, &length));
        CHECK_EQUAL(SDPCM_HEADER_SIZE, offset);
        CHECK_EQUAL(20, length);
    }

    TEST(SdpcmFrameTests, FramesPadToWordsUpToABlockAndToBlocksPastIt)
    {
        CHECK_EQUAL(12, SdpcmPaddedLength(12));
        CHECK_EQUAL(16, SdpcmPaddedLength(13));
        CHECK_EQUAL(512, SdpcmPaddedLength(510));
        CHECK_EQUAL(512, SdpcmPaddedLength(512));
        CHECK_EQUAL(1024, SdpcmPaddedLength(513));
        CHECK_EQUAL(1024, SdpcmPaddedLength(1024));
        CHECK_EQUAL(1536, SdpcmPaddedLength(1448));

        memset(frame, 0xAA, sizeof(frame));
        CHECK_EQUAL(1536, SdpcmWriteFrame(frame, 1448 - SDPCM_HEADER_SIZE, 0, SDPCM_CHANNEL_DATA));

        for (uint32_t i = 1448; i < 1536; i++)
        {
            CHECK_EQUAL(0, frame[i]);
        }
    }

    TEST(SdpcmFrameTests, EmptyAndInconsistentHeadersAreTold)
    {
        memset(frame, 0, sizeof(frame));
        CHECK_EQUAL(SDPCM_EMPTY, SdpcmParseHeader(frame, 2048, &header));

        SdpcmWriteFrame(frame, 100, 1, SDPCM_CHANNEL_EVENT);
        frame[2] ^= 0x01;
        CHECK_EQUAL(SDPCM_BAD_CHECKSUM, SdpcmParseHeader(frame, 2048, &header));

        SdpcmWriteFrame(frame, 100, 1, SDPCM_CHANNEL_EVENT);
        CHECK_EQUAL(SDPCM_BAD_LENGTH, SdpcmParseHeader(frame, 100, &header));

        //  Lengths under the headers, with a consistent complement.

        frame[0] = 8;
        frame[1] = 0;
        frame[2] = static_cast<uint8_t>(~8);
        frame[3] = 0xFF;
        CHECK_EQUAL(SDPCM_BAD_LENGTH, SdpcmParseHeader(frame, 2048, &header));
    }

    TEST(SdpcmFrameTests, PayloadOffsetMustLieInTheFrame)
    {
        uint32_t offset = 0;
        uint32_t length = 0;

        SdpcmWriteFrame(frame, 40, 1, SDPCM_CHANNEL_DATA);
        CHECK_EQUAL(SDPCM_OK, SdpcmParseHeader(frame, 2048, &header));

        header.data_offset = 11;
        CHECK_EQUAL(SDPCM_BAD_OFFSET, SdpcmPayload(&header, &offset, &length));

        header.data_offset = 53;
        CHECK_EQUAL(SDPCM_BAD_OFFSET, SdpcmPayload(&header, &offset, &length));

        header.data_offset = 52;
        CHECK_EQUAL(SDPCM_OK, SdpcmPayload(&header, &offset, &length));
        CHECK_EQUAL(0, length);
    }

    TEST(SdpcmFrameTests, CreditWindowWrapsAroundSequence255)
    {
        CHECK_TRUE(SdpcmCanSend(0xFF, 0x00));       //  OpenBSD's start: one frame of credit
        CHECK_FALSE(SdpcmCanSend(0x00, 0x00));
        CHECK_TRUE(SdpcmCanSend(10, 11));
        CHECK_TRUE(SdpcmCanSend(10, 10 + 127));
        CHECK_FALSE(SdpcmCanSend(10, 10 + 128));
        CHECK_FALSE(SdpcmCanSend(11, 10));
        CHECK_TRUE(SdpcmCanSend(250, 4));
        CHECK_FALSE(SdpcmCanSend(4, 250));
    }

    TEST(SdpcmFrameTests, RandomHeadersNeverYieldAPayloadPastTheFrame)
    {
        for (uint32_t round = 0; round < 100000; round++)
        {
            uint32_t offset = 0;
            uint32_t length = 0;

            for (uint32_t i = 0; i < SDPCM_HEADER_SIZE; i++)
            {
                frame[i] = static_cast<uint8_t>(NextRandom());
            }

            //  Half the time, a consistent length, so the payload checks run.

            if ((round & 1) != 0)
            {
                const uint32_t frame_length = NextRandom() & 0xFFFF;

                frame[0] = static_cast<uint8_t>(frame_length);
                frame[1] = static_cast<uint8_t>(frame_length >> 8);
                frame[2] = static_cast<uint8_t>(~frame_length);
                frame[3] = static_cast<uint8_t>(~frame_length >> 8);
            }

            if ((SdpcmParseHeader(frame, 2048, &header) == SDPCM_OK) && (SdpcmPayload(&header, &offset, &length) == SDPCM_OK))
            {
                CHECK_TRUE(offset >= SDPCM_HEADER_SIZE);
                CHECK_TRUE(offset + length == header.length);
                CHECK_TRUE(header.length <= 2048);
            }
        }
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(BcdcTests)
    {
        uint8_t message[256];
        BcdcReply reply;
    };
#pragma GCC diagnostic pop

    TEST(BcdcTests, CommandsCarryTheirIdAndDirection)
    {
        const uint8_t data[4] = {0, 0, 0, 0};

        CHECK_EQUAL(BCDC_HEADER_SIZE + 4, BcdcWriteCommand(message, BCDC_COMMAND_SET_PM, 1, 0x1234, data, sizeof(data)));
        CHECK_EQUAL(86, Little32(message));
        CHECK_EQUAL(4, Little32(message + 4));
        CHECK_EQUAL(0x12340002, Little32(message + 8));
        CHECK_EQUAL(0, Little32(message + 12));

        BcdcWriteCommand(message, BCDC_COMMAND_GET_VERSION, 0, 7, nullptr, 4);
        CHECK_EQUAL(0x00070000, Little32(message + 8));
        CHECK_EQUAL(0, Little32(message + BCDC_HEADER_SIZE));
    }

    TEST(BcdcTests, VariablesAreNameNulValue)
    {
        const uint8_t value[2] = {0x34, 0x12};

        const uint32_t set = BcdcWriteVariable(message, sizeof(message), 1, 3, "mpc", value, sizeof(value));

        CHECK_EQUAL(BCDC_HEADER_SIZE + 6, set);
        CHECK_EQUAL(BCDC_COMMAND_SET_VAR, Little32(message));
        CHECK_EQUAL(6, Little32(message + 4));
        CHECK_EQUAL(0, memcmp("mpc\0\x34\x12", message + BCDC_HEADER_SIZE, 6));

        //  A get leaves zeroed room for the answer.

        const uint32_t get = BcdcWriteVariable(message, sizeof(message), 0, 4, "ver", nullptr, 128);

        CHECK_EQUAL(BCDC_HEADER_SIZE + 4 + 128, get);
        CHECK_EQUAL(BCDC_COMMAND_GET_VAR, Little32(message));
        CHECK_EQUAL(0x00040000, Little32(message + 8));

        for (uint32_t i = 0; i < 128; i++)
        {
            CHECK_EQUAL(0, message[BCDC_HEADER_SIZE + 4 + i]);
        }

        CHECK_EQUAL(0, BcdcWriteVariable(message, sizeof(message), 0, 4, "ver", nullptr, 237));
        CHECK_EQUAL(0, BcdcWriteVariable(message, 8, 0, 4, "ver", nullptr, 0));
    }

    TEST(BcdcTests, RepliesReportIdErrorAndATrimmedPayload)
    {
        BcdcWriteCommand(message, BCDC_COMMAND_GET_VAR, 0, 9, nullptr, 8);
        message[8] |= 0x01;
        message[12] = 0xFE;
        message[13] = 0xFF;
        message[14] = 0xFF;
        message[15] = 0xFF;

        CHECK_EQUAL(BCDC_OK, BcdcParseReply(message, BCDC_HEADER_SIZE + 8, &reply));
        CHECK_EQUAL(9, reply.id);
        CHECK_TRUE(reply.error);
        CHECK_EQUAL(-2, reply.status);
        CHECK_EQUAL(8, reply.payload_length);
        POINTERS_EQUAL(message + BCDC_HEADER_SIZE, reply.payload);

        //  A header claiming more than arrived is cut to what did.

        message[4] = 200;
        CHECK_EQUAL(BCDC_OK, BcdcParseReply(message, BCDC_HEADER_SIZE + 8, &reply));
        CHECK_EQUAL(8, reply.payload_length);

        CHECK_EQUAL(BCDC_TOO_SHORT, BcdcParseReply(message, BCDC_HEADER_SIZE - 1, &reply));
    }

    TEST(BcdcTests, DataHeaderOffsetIsInWords)
    {
        uint8_t data[32] = {0x20, 0, 0, 2};
        uint32_t offset = 0;

        CHECK_EQUAL(BCDC_OK, BcdcDataPayload(data, sizeof(data), &offset));
        CHECK_EQUAL(12, offset);

        data[3] = 7;
        CHECK_EQUAL(BCDC_OK, BcdcDataPayload(data, sizeof(data), &offset));
        CHECK_EQUAL(32, offset);

        data[3] = 8;
        CHECK_EQUAL(BCDC_TOO_SHORT, BcdcDataPayload(data, sizeof(data), &offset));
        CHECK_EQUAL(BCDC_TOO_SHORT, BcdcDataPayload(data, 3, &offset));
    }

    TEST(BcdcTests, ADataHeaderSentIsVersionTwoWithThePayloadRightAfter)
    {
        uint8_t data[BCDC_DATA_HEADER_SIZE + 14];
        uint32_t offset = 0;

        memset(data, 0xAA, sizeof(data));

        CHECK_EQUAL(BCDC_DATA_HEADER_SIZE, BcdcWriteDataHeader(data));
        CHECK_EQUAL(0x20, data[0]);
        CHECK_EQUAL(0, data[1]);
        CHECK_EQUAL(0, data[2]);
        CHECK_EQUAL(0, data[3]);
        CHECK_EQUAL(BCDC_OK, BcdcDataPayload(data, sizeof(data), &offset));
        CHECK_EQUAL(BCDC_DATA_HEADER_SIZE, offset);
        CHECK_EQUAL(0xAA, data[BCDC_DATA_HEADER_SIZE]);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(NvramTests)
    {
        uint8_t out[256];

        uint32_t Condense(const char *text)
        {
            return NvramCondense(reinterpret_cast<const uint8_t *>(text), static_cast<uint32_t>(strnlen(text, 1024)), out, sizeof(out));
        }
    };
#pragma GCC diagnostic pop

    TEST(NvramTests, CommentsBlankLinesAndCarriageReturnsGo)
    {
        const uint32_t length = Condense("# a comment\r\nboardtype=0x6e4\r\n\nmanfid=0x2d0 # kept\n   \n#another\nccode=0\n");
        const char expected[] = "boardtype=0x6e4\0manfid=0x2d0 # kept\0   \0ccode=0";

        CHECK_EQUAL(0, memcmp(expected, out, sizeof(expected)));

        //  The lines and their NULs are 48 bytes, a whole number of words, so a whole word of NULs follows: 13 words,
        //      then the token.

        CHECK_EQUAL(48, sizeof(expected));
        CHECK_EQUAL(52 + 4, length);
        CHECK_EQUAL(0, Little32(out + 48));
        CHECK_EQUAL(13 | ((~13u & 0xFFFF) << 16), Little32(out + 52));
    }

    TEST(NvramTests, TextWithoutAFinalNewlineStillEndsInANul)
    {
        const uint32_t length = Condense("ab=1");

        CHECK_EQUAL(8 + 4, length);
        CHECK_EQUAL(0, memcmp("ab=1\0\0\0\0", out, 8));
        CHECK_EQUAL(2 | ((~2u & 0xFFFF) << 16), Little32(out + 8));

        //  Ending on a word boundary still gets a whole word of NULs.

        CHECK_EQUAL(8 + 4, Condense("abc\n"));
        CHECK_EQUAL(0, memcmp("abc\0\0\0\0\0", out, 8));
    }

    TEST(NvramTests, OutputThatDoesNotFitIsRefused)
    {
        char text[300];

        memset(text, 'x', sizeof(text) - 1);
        text[sizeof(text) - 1] = '\0';

        CHECK_EQUAL(0, Condense(text));

        //  253 bytes pad to 256, and the token makes 260; 252 pad to 256 too.  250 pad to 252, and fit exactly.

        text[253] = '\0';
        CHECK_EQUAL(0, Condense(text));
        text[250] = '\0';
        CHECK_EQUAL(256, Condense(text));
    }

    TEST(NvramTests, OnlyAWholeLineCommentIsDropped)
    {
        Condense("a=1\n  #b=2\n#c=3\nd=4\n");

        CHECK_EQUAL(0, memcmp("a=1\0  #b=2\0d=4\0", out, 15));
    }
} // namespace
