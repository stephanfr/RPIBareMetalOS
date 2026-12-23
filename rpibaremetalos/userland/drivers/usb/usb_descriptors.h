// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  USB descriptors, parsed from the bytes a device sent.  Every length is checked against the bytes received, never
//      taken on the device's word.  Pure, so the host tests compile it as it is.

#include <stdint.h>

#define USB_DESCRIPTOR_DEVICE               1
#define USB_DESCRIPTOR_CONFIGURATION        2
#define USB_DESCRIPTOR_INTERFACE            4
#define USB_DESCRIPTOR_ENDPOINT             5

#define USB_DEVICE_DESCRIPTOR_LENGTH        18
#define USB_CONFIGURATION_DESCRIPTOR_LENGTH 9
#define USB_INTERFACE_DESCRIPTOR_LENGTH     9
#define USB_ENDPOINT_DESCRIPTOR_LENGTH      7

#define USB_MAX_INTERFACES                  4

#define USB_ENDPOINT_IN                     0x80
#define USB_ENDPOINT_TRANSFER_BULK          2

struct UsbDeviceDescriptor
{
    bool valid_;
    uint16_t usb_version_; //  BCD: 0x0200 for USB 2.0
    uint8_t class_;        //  0: each interface names its own
    uint8_t subclass_;
    uint8_t protocol_;
    uint8_t max_packet_0_;
    uint16_t vendor_id_;
    uint16_t product_id_;
    uint8_t configurations_;
};

struct UsbEndpoint
{
    uint8_t address_; //  0: none; bit 7 set for IN
    uint16_t max_packet_;
};

//  An interface's alternate setting 0, with its first bulk IN and bulk OUT endpoints.

struct UsbInterface
{
    uint8_t number_;
    uint8_t class_;
    uint8_t subclass_;
    uint8_t protocol_;
    UsbEndpoint bulk_in_;
    UsbEndpoint bulk_out_;
};

struct UsbConfiguration
{
    bool valid_;
    uint8_t value_; //  SET_CONFIGURATION's argument
    uint16_t total_length_;
    uint32_t interface_count_; //  at most USB_MAX_INTERFACES; later interfaces are left out
    UsbInterface interfaces_[USB_MAX_INTERFACES];
};

//  The device descriptor in 'bytes'; not valid_ when fewer than 18 bytes came or the header is wrong.

UsbDeviceDescriptor ParseDeviceDescriptor(const uint8_t *bytes, uint32_t length);

//  wTotalLength from a configuration descriptor's first 9 bytes; 0 when they are not one.

uint16_t ConfigurationTotalLength(const uint8_t *bytes, uint32_t length);

//  A configuration descriptor and what follows it, up to wTotalLength or 'length', whichever is shorter.  A
//      descriptor cut off by the end, or one too short to be what its type says, ends the walk; what came before
//      stays.  Endpoints before any interface, and alternate settings other than 0, are skipped.

UsbConfiguration ParseConfiguration(const uint8_t *bytes, uint32_t length);
