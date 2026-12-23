// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The usb channel: the kernel's calls to the USB host driver (userland/drivers/usb/).  Part of the user ABI
//      (include/uapi): plain C, also included by the kernel.
//
//  The driver serves the channel once its controller is up.  USB_OP_LIST returns the devices it has enumerated, one
//      record each: the address, the port path from the root port, the speed, and the device descriptor's identity.
//
//  A USB mass-storage device (BOT, SCSI) is reached by its address: USB_OP_CAPACITY, USB_OP_READ_BLOCKS,
//      USB_OP_WRITE_BLOCKS and USB_OP_SENSE.  The blocks move through the data area at USB_DATA_BLOCKS_OFFSET, at most
//      USB_DATA_BLOCKS_SIZE bytes a call: the kernel puts a write's blocks there before the call and finds a read's
//      there after the reply.  The kernel's side is the CLI (`usb capacity`, `usb read`, `usb write`); a block device
//      over it is later work.
//
//  The driver's argument is USB_ARGUMENT(bus_address): the bus address of the channel's data area, which is the one
//      window EL2 lets the controller DMA into.  The driver keeps 0x0000-0x0FFF and 0x5000-0x5FFF for its own
//      transfers (SETUP packets, descriptors, CBWs and CSWs); every buffer must start below
//      USB_DATA_SIZE - 2 * USB_MAX_TRANSFER and be 4-byte aligned, or EL2 refuses it.

#include <stdint.h>

#include "channels.h"

#define CHANNEL_NAME_USB                "usb"

#define USB_DATA_SIZE                   0x10000
#define USB_MAX_TRANSFER                0x4000
#define USB_MAX_PACKET                  512

#define USB_ARGUMENT(bus_address)       ((uint32_t)(bus_address))
#define USB_ARGUMENT_BUS(argument)      ((uint32_t)(argument))

#define USB_DATA_BLOCKS_OFFSET          0x1000
#define USB_DATA_BLOCKS_SIZE            0x4000

#define USB_OP_LIST                     1       /* a UsbRequest; a UsbListReply */
#define USB_OP_CAPACITY                 2       /* a UsbBlockRequest naming the device; a UsbBlockReply */
#define USB_OP_READ_BLOCKS              3       /* a UsbBlockRequest; a UsbBlockReply, the blocks in the data area */
#define USB_OP_WRITE_BLOCKS             4       /* a UsbBlockRequest, the blocks in the data area; a UsbBlockReply */
#define USB_OP_SENSE                    5       /* a UsbBlockRequest naming the device; a UsbBlockReply's sense */

#define USB_SUCCESS                     0
#define USB_BAD_REQUEST                 -1
#define USB_IO_FAILED                   -2      /* the controller failed the transfer after its retries */
#define USB_NO_DEVICE                   -3      /* no mass-storage device at that address */
#define USB_COMMAND_FAILED              -4      /* the device failed the command: the reply carries its sense */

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
    uint32_t blocks;                        /* blocks * the block size: at most USB_DATA_BLOCKS_SIZE */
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
