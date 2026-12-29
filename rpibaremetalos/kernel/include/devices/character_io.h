// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>

#include <character_io>

#include "os_entity.h"

class CharacterIODevice : public OSEntity, public minstd::character_io_interface<unsigned int>
{
public:
    CharacterIODevice() = delete;

    CharacterIODevice(bool permanent,
                      const char *name,
                      const char *alias)
        : OSEntity(permanent, name, alias)
    {
    }

    virtual ~CharacterIODevice()
    {
    }

    OSEntityTypes OSEntityType() const noexcept override
    {
        return OSEntityTypes::CHARACTER_DEVICE;
    }

    //  Stops polling for input, so a reader with nothing to read blocks instead of spinning.  False if the device
    //      cannot.  Once, before any task reads.

    virtual bool EnableInterruptDrivenInput()
    {
        return false;
    }

    //  For a UART an EL0 driver runs: lets its interrupt reach the interrupt controller, for the driver to take.
    //      False if it can't.  Once, at boot.

    virtual bool EnableInterruptSource()
    {
        return false;
    }

    //  A character, if one is waiting, without blocking.  False if none, or the device can't tell.

    virtual bool TryGetc(unsigned int &c)
    {
        (void)c;
        return false;
    }

    //  Bits per second, for a device on a serial line; 0 for any other.

    virtual uint32_t LineSpeed() const
    {
        return 0;
    }

    //  Text that another writer's output can't land inside, where the device can manage it.

    virtual void Write(const char *text, size_t length)
    {
        for (size_t i = 0; i < length; i++)
        {
            putc(static_cast<unsigned char>(text[i]));
        }
    }

    CharacterIODevice &operator <<(const char *str)
    {
        while (*str)
        {
            putc(*str++);
        }

        return *this;
    } 
};

//  Fans output (putc) out to two CharacterIODevices; input (getc) comes
//      only from the primary device, since a secondary output-only sink
//      (e.g. ConsoleVideoFrameBuffer) has no way to produce input.

class TeeCharacterIODevice : public CharacterIODevice
{
public:
    TeeCharacterIODevice(CharacterIODevice &primary, CharacterIODevice &secondary, const char *alias)
        : CharacterIODevice(true, "TeeCharacterIODevice", alias),
          primary_(primary),
          secondary_(secondary)
    {
    }

    void putc(unsigned int c) override
    {
        primary_.putc(c);
        secondary_.putc(c);
    }

    void Write(const char *text, size_t length) override
    {
        primary_.Write(text, length);
        secondary_.Write(text, length);
    }

    unsigned int getc(void) override
    {
        return primary_.getc();
    }

private:
    CharacterIODevice &primary_;
    CharacterIODevice &secondary_;
};
