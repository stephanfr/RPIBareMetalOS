// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <fixed_string>
#include <string_view>

//  A line typed at a terminal, and what to show for it, so that the line read is always the line on the screen.  Both characters
//      that a Backspace key may send erase.  Keys that show nothing, such as the arrows, are dropped, and so is what doesn't fit.

template <size_t MAX_LENGTH>
class LineEditor
{
private:
    static constexpr char BACKSPACE = 0x08;
    static constexpr char ESCAPE = 0x1B;
    static constexpr char DELETE = 0x7F;

    typedef enum class EscapeState : uint32_t
    {
        NONE = 0,
        STARTED,
        PARAMETERS,         //  after ESC [, up to a final byte from '@' to '~'
        LAST_CHARACTER,     //  after ESC O
    } EscapeState;

public:
    typedef struct Typed
    {
        bool line_ended_;
        minstd::string_view echo_;
    } Typed;

    Typed Type(char c)
    {
        if (InEscapeSequence(c))
        {
            return {};
        }

        if ((c == '\n') || (c == '\r'))
        {
            return {.line_ended_ = true, .echo_ = "\n"};
        }

        if ((c == BACKSPACE) || (c == DELETE))
        {
            if (line_.empty())
            {
                return {};
            }

            line_.pop_back();

            return {.line_ended_ = false, .echo_ = "\x08 \x08"};
        }

        const bool text = (static_cast<uint8_t>(c) >= ' ') || (c == '\t');

        if (!text || (line_.length() >= MAX_LENGTH))
        {
            return {};
        }

        line_.push_back(c);

        return {.line_ended_ = false, .echo_ = minstd::string_view(line_.data() + line_.length() - 1, 1)};
    }

    const minstd::string &Line() const
    {
        return line_;
    }

    void Clear()
    {
        line_.clear();
    }

private:
    minstd::fixed_string<MAX_LENGTH> line_;
    EscapeState escape_ = EscapeState::NONE;

    //  A control character cuts a sequence short, and still counts.  So does the key after an Escape by itself.

    bool InEscapeSequence(char c)
    {
        if (c == ESCAPE)
        {
            escape_ = EscapeState::STARTED;
            return true;
        }

        if ((static_cast<uint8_t>(c) < ' ') || (c == DELETE))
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
