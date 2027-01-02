// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The usb channel: calls to the USB host driver (userland/drivers/usb/).  Part of the user ABI
//      (include/uapi): plain C, also included by the kernel.
//
//  The driver serves the channel once its controller is up.  USB_OP_LIST returns the devices it has enumerated, one
//      record each: the address, the port path from the root port, the speed, and the device descriptor's identity.
//
//  A USB mass-storage device (BOT, SCSI) is reached by its address: USB_OP_CAPACITY, USB_OP_READ_BLOCKS,
//      USB_OP_WRITE_BLOCKS and USB_OP_SENSE.  The blocks are the call's data, at most USB_DATA_SIZE bytes.
//
//  The driver's argument is USB_ARGUMENT(bus_address): the bus address of the controller's DMA memory (user_devices.h),
//      USB_DMA_SIZE bytes, which is the one window EL2 lets it use.  Every buffer in it must start below
//      USB_DMA_SIZE - 2 * USB_MAX_TRANSFER and be 4-byte aligned, or EL2 refuses it.  No client has that memory: the driver
//      copies blocks between it and the channel's data area.

#include <stdint.h>

#include "channels.h"

#define CHANNEL_NAME_USB                "usb"

#define USB_DATA_SIZE                   0x4000
#define USB_DMA_SIZE                    0x10000
#define USB_MAX_TRANSFER                0x4000
#define USB_MAX_PACKET                  512

#define USB_ARGUMENT(bus_address)       ((uint32_t)(bus_address))
#define USB_ARGUMENT_BUS(argument)      ((uint32_t)(argument))

//  What a client may ask for is on its lines for this channel (program_record.h): USB_OP_CAPACITY and USB_OP_SENSE need either of the last two.

#define USB_SCOPE_LIST                  "list"
#define USB_SCOPE_READ_BLOCKS           "read-blocks"
#define USB_SCOPE_WRITE_BLOCKS          "write-blocks"

#define USB_UNDERSTANDS                 "list read-blocks write-blocks"

#define USB_OP_LIST                     1       /* a UsbRequest; a UsbListReply */
#define USB_OP_CAPACITY                 2       /* a UsbBlockRequest naming the device; a UsbBlockReply */
#define USB_OP_READ_BLOCKS              3       /* a UsbBlockRequest; a UsbBlockReply, with the blocks as its data */
#define USB_OP_WRITE_BLOCKS             4       /* a UsbBlockRequest, with the blocks as its data; a UsbBlockReply */
#define USB_OP_SENSE                    5       /* a UsbBlockRequest naming the device; a UsbBlockReply's sense */

#define USB_SUCCESS                     0
#define USB_BAD_REQUEST                 -1
#define USB_IO_FAILED                   -2      /* the controller failed the transfer after its retries */
#define USB_NO_DEVICE                   -3      /* no mass-storage device at that address */
#define USB_COMMAND_FAILED              -4      /* the device failed the command: the reply carries its sense */
#define USB_NOT_PERMITTED               -5      /* not in the client's record */

#define USB_MAX_DEVICES                 16
#define USB_PORT_PATH_LENGTH            16      /* "1", "1.1", "1.1.3", and its NUL */

#define USB_SPEED_HIGH                  0
#define USB_SPEED_FULL                  1
#define USB_SPEED_LOW                   2

typedef struct UsbRequest
{
    uint32_t operation;
} UsbRequest;

typedef struct UsbDeviceRecord
{
    uint32_t address;                       /* 1-127 */
    char port_path[USB_PORT_PATH_LENGTH];   /* the root port is "1"; a hub's port appends ".n" */
    uint32_t speed;                         /* USB_SPEED_* */
    uint16_t vendor_id;
    uint16_t product_id;
    uint8_t device_class;
    uint8_t device_subclass;
    uint8_t device_protocol;
    uint8_t reserved;
} UsbDeviceRecord;

typedef struct UsbBlockRequest
{
    uint32_t operation;
    uint32_t device_address;                /* a mass-storage device's address, from USB_OP_LIST */
    uint32_t lba;
    uint32_t blocks;                        /* blocks * the block size: at most USB_DATA_SIZE */
} UsbBlockRequest;

typedef struct UsbBlockReply
{
    int32_t result;
    uint32_t block_size;                    /* USB_OP_CAPACITY, and the size the blocks moved in */
    uint32_t block_count;                   /* USB_OP_CAPACITY: the last LBA plus one */
    uint32_t blocks;                        /* USB_OP_READ_BLOCKS and USB_OP_WRITE_BLOCKS: blocks moved */
    uint8_t sense_key;                      /* USB_COMMAND_FAILED and USB_OP_SENSE: the device's sense data */
    uint8_t sense_code;
    uint8_t sense_qualifier;
    uint8_t reserved;
} UsbBlockReply;

typedef struct UsbListReply
{
    int32_t result;
    uint32_t count;                         /* records filled, at most USB_MAX_DEVICES */
    UsbDeviceRecord devices[USB_MAX_DEVICES];
} UsbListReply;
