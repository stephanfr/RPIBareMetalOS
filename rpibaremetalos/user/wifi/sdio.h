// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  An SDIO card on an SDHCI host (sdhci.h): bring-up, then CMD52 byte access and CMD53 multi-byte access to its
//      functions.  Function 0 is the card's common registers (CCCR at 0x00, each function's FBR at n * 0x100).
//      Results are SDHCI_*.

#include <stdint.h>

#include "sdhci.h"

#define SDIO_CCCR_IO_ENABLE             0x02
#define SDIO_CCCR_IO_READY              0x03
#define SDIO_CCCR_INT_ENABLE            0x04    /* bit 0 the master enable, bit n function n's */
#define SDIO_CCCR_INT_PENDING           0x05
#define SDIO_CCCR_IO_ABORT              0x06
#define SDIO_CCCR_BUS_INTERFACE         0x07
#define SDIO_CCCR_BUS_SPEED             0x13    /* bit 0 the card supports high speed, bit 1 enables it */

#define SDIO_MAX_BYTES                  512     /* one CMD53 in byte mode */
#define SDIO_MAX_BLOCKS                 511     /* one CMD53 in block mode */
#define SDIO_FUNCTIONS                  3       /* 0, and the chip's 1 (backplane) and 2 (frames) */

class Sdio
{
public:
    //  Before anything else: the host the card is on.

    void Attach(SdhciHost &host)
    {
        host_ = &host;
    }

    SdhciHost &Host()
    {
        return *host_;
    }

    //  The I/O reset (CCCR RES), so a card a killed driver left selected starts again from CMD5; then CMD0, CMD5 until
    //      the card is ready, CMD3 and CMD7; then four data lines, at high speed (50 MHz) if 'high_speed' and the card
    //      supports it and at default speed (25 MHz) otherwise, and the block sizes for functions 1 and 2.  SDHCI_OK
    //      when the card answers each step.

    int Initialize(bool high_speed);

    int Read8(uint32_t function, uint32_t address, uint8_t *value);
    int Write8(uint32_t function, uint32_t address, uint8_t value);

    //  'length' bytes, a multiple of 4 up to SDIO_MAX_BYTES, from or to consecutive addresses.

    int ReadBytes(uint32_t function, uint32_t address, uint32_t *buffer, uint32_t length);
    int WriteBytes(uint32_t function, uint32_t address, const uint32_t *buffer, uint32_t length);

    //  Any length that is a multiple of 4: whole blocks of the function's block size in block mode, the rest in byte
    //      mode.  'increment' steps the address with the data; without it every byte goes to one address, a FIFO.

    int Read(uint32_t function, uint32_t address, bool increment, uint32_t *buffer, uint32_t length);
    int Write(uint32_t function, uint32_t address, bool increment, const uint32_t *buffer, uint32_t length);

    //  Sets the function's enable bit, then waits up to 'timeout_ms' for it to report ready.

    int EnableFunction(uint32_t function, uint32_t timeout_ms);
    int DisableFunction(uint32_t function);

    //  Stops a transfer to the function that went wrong part way.

    int Abort(uint32_t function);

    //  Lets 'functions' (bit n for function n) interrupt over DAT1, and has the host signal that interrupt alone: its
    //      command and data interrupts stay polled.  The line stays asserted until the card's own source is cleared.

    int EnableCardInterrupt(uint8_t functions);

    //  Turns the host's card interrupt off and on again, once the card's source is cleared: a controller that latches
    //      the interrupt instead of following DAT1 only signals the next one after this.

    void RearmCardInterrupt();

    uint32_t BusWidth() const
    {
        return bus_width_;
    }

    uint32_t ClockHz() const
    {
        return clock_hz_;
    }

private:
    SdhciHost *host_ = nullptr;
    uint32_t relative_card_address_ = 0;
    uint32_t ocr_ = 0;
    uint32_t functions_ = 0; //  I/O functions besides function 0
    uint32_t bus_width_ = 1;
    uint32_t clock_hz_ = 0;
    uint32_t block_size_[SDIO_FUNCTIONS] = {};

    int CheckResponse();
    int Direct(uint32_t argument, uint8_t *value);
    int Extended(bool write, uint32_t function, uint32_t address, bool increment, bool blocks, uint32_t *buffer, uint32_t count);
    int Transfer(bool write, uint32_t function, uint32_t address, bool increment, uint32_t *buffer, uint32_t length);
    int SetBlockSize(uint32_t function, uint32_t size);
    int OperatingConditions();
    int UseFourDataLines();
    int UseClock(bool high_speed);
};
