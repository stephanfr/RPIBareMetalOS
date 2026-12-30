// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <string.h>

#include "../../kernel/src/c/devices/usb_calls.cpp"

namespace
{
    constexpr uint32_t BLOCK_SIZE = 512;
    constexpr uint32_t BLOCKS = 2;

    //  A driver that answers with whatever a test sets.

    struct FakeDriver
    {
        int channel_result_ = CHANNEL_SUCCESS;
        UsbListReply devices_ = {};
        UsbBlockReply blocks_ = {};
        size_t data_returned_ = 0;

        UsbBlockRequest request_ = {};
        minstd::byte_view data_;
    };

    FakeDriver driver;

    void AnswerWithBlocks(uint32_t blocks, size_t data_returned)
    {
        driver.blocks_ = {.result = USB_SUCCESS, .block_size = BLOCK_SIZE, .block_count = 100, .blocks = blocks};
        driver.data_returned_ = data_returned;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(UsbCallTests)
    {
        uint8_t data[BLOCKS * BLOCK_SIZE];

        void setup() override
        {
            driver = FakeDriver{};
        }
    };
#pragma GCC diagnostic pop
} // namespace

UsbAnswer AskUsb(const UsbCall &call)
{
    if (driver.channel_result_ != CHANNEL_SUCCESS)
    {
        return {.channel_result_ = driver.channel_result_, .received_ = 0};
    }

    if (call.request_.length() == sizeof(UsbRequest))
    {
        CHECK_EQUAL(sizeof(UsbListReply), call.reply_.length());
        call.reply_.put(BytesOf(driver.devices_));

        return {.channel_result_ = CHANNEL_SUCCESS, .received_ = 0};
    }

    CHECK_EQUAL(sizeof(UsbBlockRequest), call.request_.length());
    CHECK_EQUAL(sizeof(UsbBlockReply), call.reply_.length());
    memcpy(&driver.request_, call.request_.data(), sizeof(driver.request_));
    driver.data_ = call.data_;
    call.reply_.put(BytesOf(driver.blocks_));

    return {.channel_result_ = CHANNEL_SUCCESS, .received_ = driver.data_returned_};
}

namespace
{
    TEST(UsbCallTests, RequestsNameTheDeviceAndItsBlocks)
    {
        AnswerWithBlocks(BLOCKS, sizeof(data));

        CHECK_TRUE(UsbReadBlocks(5, 77, BLOCKS, minstd::byte_region(data)).Succeeded());
        CHECK_EQUAL(USB_OP_READ_BLOCKS, driver.request_.operation);
        CHECK_EQUAL(5, driver.request_.device_address);
        CHECK_EQUAL(77, driver.request_.lba);
        CHECK_EQUAL(BLOCKS, driver.request_.blocks);
        CHECK_TRUE(driver.data_.empty());

        CHECK_TRUE(UsbWriteBlocks(6, 78, BLOCKS, minstd::byte_view(data)).Succeeded());
        CHECK_EQUAL(USB_OP_WRITE_BLOCKS, driver.request_.operation);
        CHECK_EQUAL(6, driver.request_.device_address);
        CHECK_EQUAL(78, driver.request_.lba);
        CHECK_EQUAL(sizeof(data), driver.data_.length());

        CHECK_TRUE(UsbCapacity(7).Succeeded());
        CHECK_EQUAL(USB_OP_CAPACITY, driver.request_.operation);
        CHECK_EQUAL(7, driver.request_.device_address);
    }

    TEST(UsbCallTests, CountsPastTheRequestAreCutBack)
    {
        AnswerWithBlocks(1000, sizeof(data));

        const UsbBlockCall read = UsbReadBlocks(1, 0, BLOCKS, minstd::byte_region(data));

        CHECK_TRUE(read.Succeeded());
        CHECK_EQUAL(BLOCKS, read.reply_.blocks);
        CHECK_EQUAL(BLOCKS, UsbWriteBlocks(1, 0, BLOCKS, minstd::byte_view(data)).reply_.blocks);

        driver.devices_ = {.result = USB_SUCCESS, .count = 1000, .devices = {}};

        CHECK_EQUAL(USB_MAX_DEVICES, UsbList().reply_.count);
    }

    TEST(UsbCallTests, AReadWhoseDataIsNotItsBlocksFails)
    {
        constexpr size_t WRONG_LENGTHS[] = {0, sizeof(data) - 1, sizeof(data) + 1};

        for (const size_t returned : WRONG_LENGTHS)
        {
            AnswerWithBlocks(BLOCKS, returned);
            CHECK_FALSE(UsbReadBlocks(1, 0, BLOCKS, minstd::byte_region(data)).Succeeded());
        }

        AnswerWithBlocks(BLOCKS, sizeof(data));
        driver.blocks_.block_size = 0x80000200;

        CHECK_FALSE(UsbReadBlocks(1, 0, BLOCKS, minstd::byte_region(data)).Succeeded());
    }

    TEST(UsbCallTests, FailuresOfTheChannelAndTheDriverAreReported)
    {
        driver.devices_.result = USB_BAD_REQUEST;
        driver.blocks_.result = USB_COMMAND_FAILED;
        driver.blocks_.sense_key = 3;

        CHECK_FALSE(UsbList().Succeeded());

        const UsbBlockCall refused = UsbReadBlocks(1, 0, BLOCKS, minstd::byte_region(data));

        CHECK_FALSE(refused.Succeeded());
        CHECK_EQUAL(USB_COMMAND_FAILED, refused.reply_.result);
        CHECK_EQUAL(3, refused.reply_.sense_key);

        driver.channel_result_ = CHANNEL_NO_SERVER;

        CHECK_FALSE(UsbList().Succeeded());
        CHECK_EQUAL(CHANNEL_NO_SERVER, UsbList().channel_result_);
        CHECK_EQUAL(CHANNEL_NO_SERVER, UsbCapacity(1).channel_result_);
    }

    TEST(UsbCallTests, StorageIsTheFirstScsiBulkOnlyDevice)
    {
        UsbListReply devices = {.result = USB_SUCCESS, .count = 0, .devices = {}};

        devices.devices[0] = {.address = 1, .device_class = 0x09};
        devices.devices[1] = {.address = 2, .device_class = 0x08, .device_subclass = 0x06, .device_protocol = 0x62};
        devices.devices[2] = {.address = 3, .device_class = 0x08, .device_subclass = 0x06, .device_protocol = 0x50};
        devices.devices[3] = {.address = 4, .device_class = 0x08, .device_subclass = 0x06, .device_protocol = 0x50};

        CHECK_FALSE(FindUsbStorage(devices).has_value());

        devices.count = 2;
        CHECK_FALSE(FindUsbStorage(devices).has_value());

        devices.count = 4;
        CHECK_EQUAL(3, FindUsbStorage(devices).value());
    }
} // namespace
