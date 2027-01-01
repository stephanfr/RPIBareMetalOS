// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The DWC2 USB host controller: its registers, the bring-up from whatever state a killed predecessor left, host
//      mode, the FIFOs, the interrupts and the root port.  EL2 mediates every register access and checks every DMA
//      address and transfer size against the device's DMA memory.

#include <stdint.h>

//  DWC2 registers, offsets from the core base.

#define DWC2_GAHBCFG                    0x008
#define DWC2_GUSBCFG                    0x00C
#define DWC2_GRSTCTL                    0x010
#define DWC2_GINTSTS                    0x014
#define DWC2_GINTMSK                    0x018
#define DWC2_GRXFSIZ                    0x024
#define DWC2_GNPTXFSIZ                  0x028
#define DWC2_GSNPSID                    0x040
#define DWC2_GHWCFG2                    0x048
#define DWC2_GHWCFG3                    0x04C
#define DWC2_HPTXFSIZ                   0x100
#define DWC2_HCFG                       0x400
#define DWC2_HFIR                       0x404
#define DWC2_HFNUM                      0x408
#define DWC2_HAINT                      0x414
#define DWC2_HAINTMSK                   0x418
#define DWC2_HPRT                       0x440
#define DWC2_HCCHAR(n)                  (0x500 + 0x20 * (n))
#define DWC2_HCSPLT(n)                  (0x504 + 0x20 * (n))
#define DWC2_HCINT(n)                   (0x508 + 0x20 * (n))
#define DWC2_HCINTMSK(n)                (0x50C + 0x20 * (n))
#define DWC2_HCTSIZ(n)                  (0x510 + 0x20 * (n))
#define DWC2_HCDMA(n)                   (0x514 + 0x20 * (n))
#define DWC2_PCGCCTL                    0xE00

#define DWC2_GAHBCFG_GLBLINTRMSK        (1u << 0)
#define DWC2_GAHBCFG_DMAEN              (1u << 5)

#define DWC2_GUSBCFG_SRPCAP             (1u << 8)
#define DWC2_GUSBCFG_HNPCAP             (1u << 9)
#define DWC2_GUSBCFG_FORCEHOSTMODE      (1u << 29)
#define DWC2_GUSBCFG_FORCEDEVMODE       (1u << 30)

#define DWC2_GRSTCTL_RXFFLSH            (1u << 4)
#define DWC2_GRSTCTL_TXFFLSH            (1u << 5)
#define DWC2_GRSTCTL_TXFNUM_ALL         (0x10u << 6)
#define DWC2_GRSTCTL_AHBIDLE            (1u << 31)

#define DWC2_GINTSTS_CURMOD             (1u << 0)
#define DWC2_GINTSTS_PRTINT             (1u << 24)
#define DWC2_GINTSTS_HCHINT             (1u << 25)
#define DWC2_GINTSTS_CONIDSTSCHNG       (1u << 28)
#define DWC2_GINTSTS_DISCONNINT         (1u << 29)

#define DWC2_HPRT_CONNSTS               (1u << 0)
#define DWC2_HPRT_CONNDET               (1u << 1)
#define DWC2_HPRT_ENA                   (1u << 2)
#define DWC2_HPRT_ENACHG                (1u << 3)
#define DWC2_HPRT_OVRCURRACT            (1u << 4)
#define DWC2_HPRT_OVRCURRCHG            (1u << 5)
#define DWC2_HPRT_RES                   (1u << 6)
#define DWC2_HPRT_SUSP                  (1u << 7)
#define DWC2_HPRT_RST                   (1u << 8)
#define DWC2_HPRT_PWR                   (1u << 12)
#define DWC2_HPRT_SPD_SHIFT             17
#define DWC2_HPRT_SPD_MASK              (3u << 17)
#define DWC2_HPRT_W1C                   (DWC2_HPRT_CONNDET | DWC2_HPRT_ENA | DWC2_HPRT_ENACHG | DWC2_HPRT_OVRCURRCHG)

#define DWC2_HCCHAR_MPS_MASK            0x7FFu
#define DWC2_HCCHAR_EPNUM_SHIFT         11
#define DWC2_HCCHAR_EPDIR_IN            (1u << 15)
#define DWC2_HCCHAR_EPTYPE_SHIFT        18
#define DWC2_HCCHAR_MC_ONE              (1u << 20)
#define DWC2_HCCHAR_DEVADDR_SHIFT       22
#define DWC2_HCCHAR_CHDIS               (1u << 30)
#define DWC2_HCCHAR_CHENA               (1u << 31)

#define DWC2_HCTSIZ_XFERSIZE_MASK       0x7FFFFu
#define DWC2_HCTSIZ_PKTCNT_SHIFT        19
#define DWC2_HCTSIZ_PID_SHIFT           29
#define DWC2_HCTSIZ_PID_MASK            3u

#define DWC2_HCINT_XFERCOMPL            (1u << 0)
#define DWC2_HCINT_CHHLTD               (1u << 1)
#define DWC2_HCINT_AHBERR               (1u << 2)
#define DWC2_HCINT_STALL                (1u << 3)
#define DWC2_HCINT_NAK                  (1u << 4)
#define DWC2_HCINT_ACK                  (1u << 5)
#define DWC2_HCINT_NYET                 (1u << 6)
#define DWC2_HCINT_XACTERR              (1u << 7)
#define DWC2_HCINT_BBLERR               (1u << 8)
#define DWC2_HCINT_FRMOVRUN             (1u << 9)
#define DWC2_HCINT_DATATGLERR           (1u << 10)

#define DWC2_CORE_ID                    0x4F54
#define DWC2_ARCHITECTURE_INTERNAL_DMA  2
#define DWC2_MAX_CHANNELS               8

#define DWC2_SPEED_HIGH                 0
#define DWC2_SPEED_FULL                 1
#define DWC2_SPEED_LOW                  2

//  HCTSIZ's packet ID.  A control transfer's SETUP stage is SETUP; its data and status stages start at DATA1.

#define DWC2_PID_DATA0                  0
#define DWC2_PID_DATA2                  1
#define DWC2_PID_DATA1                  2
#define DWC2_PID_SETUP                  3

#define DWC2_ENDPOINT_CONTROL           0
#define DWC2_ENDPOINT_BULK              2

//  The DMA memory (usb.h), as the bus address the driver was given plus an offset.  The scratch page holds the SETUP
//      packet and a control transfer's data stage; IN stages are rounded up to whole packets, so the data stage's
//      room is a multiple of every control packet size.

#define DWC2_SETUP_OFFSET               0x0000
#define DWC2_CONTROL_DATA_OFFSET        0x0040
#define DWC2_CONTROL_DATA_SIZE          0x0F80

//  The controller's identity, read at start.

struct Dwc2Identity
{
    uint32_t core_id;
    uint32_t channels;
    uint32_t fifo_words;
};

//  The endpoint a channel transfer goes to.

struct Dwc2Endpoint
{
    uint32_t device_address_;
    uint32_t number_;
    uint32_t type_;       //  DWC2_ENDPOINT_*
    uint32_t max_packet_; //  at most USB_MAX_PACKET
};

//  One channel transfer: a direction, its first packet ID, and its buffer in the DMA memory.

struct Dwc2Stage
{
    bool in_;
    uint32_t pid_;    //  DWC2_PID_*
    uint32_t offset_; //  4-byte aligned, at most USB_DMA_SIZE - 2 * USB_MAX_TRANSFER
    uint32_t length_; //  at most USB_MAX_TRANSFER, and USB_MAX_TRANSFER / USB_MAX_PACKET packets
};

typedef enum class Dwc2Result : uint32_t
{
    SUCCESS = 0,
    STALL,       //  the endpoint is halted
    TIMEOUT,
    FAILED,      //  transaction errors past the retries, or the bus refused the DMA address
    BAD_REQUEST, //  outside EL2's limits or the DMA memory; nothing reached the controller
} Dwc2Result;

struct Dwc2Completion
{
    Dwc2Result result_;
    uint32_t actual_;   //  bytes moved; for IN, what the device sent
    uint32_t next_pid_; //  the packet ID the endpoint expects next
};

//  A control request's SETUP packet.

struct UsbSetup
{
    uint8_t request_type_; //  bit 7 set: the data stage is IN
    uint8_t request_;
    uint16_t value_;
    uint16_t index_;
    uint16_t length_;      //  at most DWC2_CONTROL_DATA_SIZE
};

typedef enum class RootPortEvent : uint32_t
{
    NONE = 0,
    CONNECTED,    //  a new device, reset and enabled: RootPortSpeed() says how fast
    DISCONNECTED,
} RootPortEvent;

class Dwc2Host
{
public:
    //  'bus_address' is where the controller sees its DMA memory, which this driver has at registers + DEVICE_DMA_OFFSET.

    Dwc2Host(uint32_t device, uint64_t registers, uint32_t bus_address);

    //  Reads the core's identity; false when it isn't a DWC2 core with internal DMA.

    bool Identify(Dwc2Identity &identity) const;

    //  Quiesces whatever a killed predecessor left, puts the core in host mode, sets up the FIFOs, DMA and
    //      interrupts, and powers the root port.  False on a fatal controller error.

    bool Initialize();

    //  One transfer on 'channel', retrying transaction errors up to three times.  Waits for the channel to halt,
    //      at most 'timeout_ms', and halts it itself on a timeout.

    Dwc2Completion Transfer(uint32_t channel, const Dwc2Endpoint &endpoint, const Dwc2Stage &stage, uint32_t timeout_ms);

    //  A control request on channel 0: SETUP, the data stage at DWC2_CONTROL_DATA_OFFSET if 'setup' has one, then
    //      the status stage.  'actual_' is the data stage's length.

    Dwc2Completion Control(const Dwc2Endpoint &endpoint, const UsbSetup &setup);

    //  A byte of the DMA memory, as the controller left it.

    uint8_t DataByte(uint32_t offset) const;

    //  Stores a byte in the DMA memory for the controller to send; ignored outside it.

    void SetDataByte(uint32_t offset, uint8_t value) const;

    //  'length' bytes to or from the DMA memory.  False, with nothing copied, if they aren't all in it.

    bool CopyToDma(uint32_t offset, const uint8_t *bytes, uint32_t length) const;
    bool CopyFromDma(uint32_t offset, uint8_t *bytes, uint32_t length) const;

    //  Checks the root port: on a new connection, resets it and logs its speed.

    RootPortEvent PollRootPort();

    //  The root port's speed, DWC2_SPEED_*, once connected.

    uint32_t RootPortSpeed() const
    {
        return root_port_speed_;
    }

    //  Clears every interrupt cause at the controller, then acknowledges the line so it can fire again (the kernel
    //      masks it when it fires).  Never blocks: the line is routed to the channel, whose receive is the wait.

    void ServiceInterrupt();

    uint32_t Read(uint32_t offset) const;
    void Write(uint32_t offset, uint32_t value) const;

private:
    uint32_t device_;
    uint64_t registers_;
    uint32_t bus_address_;
    uint64_t data_;
    uint32_t root_port_speed_ = DWC2_SPEED_HIGH;
    bool root_port_connected_ = false;

    bool Quiesce();
    bool EnterHostMode();
    bool SetUpFifos(uint32_t fifo_words);
    void SetUpInterrupts();
    bool ResetRootPort();
    void ClearPortChanges();

    uint32_t WaitForHalt(uint32_t channel, uint32_t timeout_ms);
    void HaltChannel(uint32_t channel);
    void WriteDataWord(uint32_t offset, uint32_t value) const;
};
