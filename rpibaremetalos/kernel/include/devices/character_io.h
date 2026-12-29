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

//  A terminal's input for a line reader, echoed.  Both characters that a Backspace key may send come out as DELETE, and keys
//      that show nothing, such as the arrows, are dropped, so the line read is always the line on the screen.

class EchoingCharacterIODevice : public minstd::character_io_interface<unsigned int>
{
private:
    static constexpr unsigned int BACKSPACE = 0x08;
    static constexpr unsigned int ESCAPE = 0x1B;
    static constexpr unsigned int DELETE = 0x7F;

    typedef enum class EscapeState : uint32_t
    {
        NONE = 0,
        STARTED,
        PARAMETERS,         //  after ESC [, up to a final byte from '@' to '~'
        LAST_CHARACTER,     //  after ESC O
    } EscapeState;

public:
    EchoingCharacterIODevice(minstd::character_io_interface<unsigned int> &input_device,
                             minstd::character_io_interface<unsigned int> &output_device)
        : input_device_(input_device),
          output_device_(output_device)
    {
    }

    void putc(unsigned int c) override
    {
        output_device_.putc(c);
    }

    unsigned int getc(void) override
    {
        unsigned int c = input_device_.getc();

        while (InEscapeSequence(c) || !(IsText(c) || IsErase(c)))
        {
            c = input_device_.getc();
        }

        if (IsErase(c))
        {
            c = DELETE;
        }

        if (c == DELETE)
        {
            output_device_.putc(BACKSPACE);
            output_device_.putc(' ');
            output_device_.putc(BACKSPACE);
        }
        else
        {
            output_device_.putc(c);
        }

        return c;
    }

private:
    minstd::character_io_interface<unsigned int> &input_device_;
    minstd::character_io_interface<unsigned int> &output_device_;

    EscapeState escape_ = EscapeState::NONE;

    static bool IsText(unsigned int c)
    {
        return ((c >= ' ') && (c != DELETE)) || (c == '\n') || (c == '\r') || (c == '\t');
    }

    static bool IsErase(unsigned int c)
    {
        return (c == BACKSPACE) || (c == DELETE);
    }

    //  A control character cuts a sequence short, and still counts.  So does the key after an Escape by itself.

    bool InEscapeSequence(unsigned int c)
    {
        if (c == ESCAPE)
        {
            escape_ = EscapeState::STARTED;
            return true;
        }

        if ((c < ' ') || (c == DELETE))
        {
            escape_ = EscapeState::NONE;
            return false;
        }

        switch (escape_)
        {
        case EscapeState::STARTED:
            escape_ = (c == '[') ? EscapeState::PARAMETERS : ((c == 'O') ? EscapeState::LAST_CHARACTER : EscapeState::NONE);
            return escape_ != EscapeState::NONE;

        case EscapeState::PARAMETERS:
            escape_ = (c < '@') ? EscapeState::PARAMETERS : EscapeState::NONE;
            return true;

        case EscapeState::LAST_CHARACTER:
            escape_ = EscapeState::NONE;
            return true;

        default:
            return false;
        }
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
