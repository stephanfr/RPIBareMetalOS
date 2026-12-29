// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "devices/character_io.h"

#include <fixed_string>
#include <string_view>

namespace
{
    using TextType = minstd::fixed_string<128>;

    class ScriptedTerminal : public minstd::character_io_interface<unsigned int>
    {
    public:
        explicit ScriptedTerminal(minstd::string_view typed)
            : typed_(typed)
        {
        }

        void putc(unsigned int c) override
        {
            shown_.push_back(static_cast<char>(c));
        }

        //  Newlines once the script has run out, so a character wrongly dropped fails a test instead of hanging it.

        unsigned int getc() override
        {
            return (next_ < typed_.length()) ? static_cast<unsigned char>(typed_[next_++]) : static_cast<unsigned int>('\n');
        }

        const minstd::string &Shown() const
        {
            return shown_;
        }

    private:
        minstd::string_view typed_;
        size_t next_ = 0;
        TextType shown_;
    };

    //  What a line reader gets, up to the newline.

    TextType Read(minstd::string_view typed)
    {
        ScriptedTerminal terminal(typed);
        EchoingCharacterIODevice device(terminal, terminal);
        TextType read;

        for (unsigned int c = device.getc(); c != '\n'; c = device.getc())
        {
            read.push_back(static_cast<char>(c));
        }

        return read;
    }

    TextType ShownFor(minstd::string_view typed)
    {
        ScriptedTerminal terminal(typed);
        EchoingCharacterIODevice device(terminal, terminal);

        while (device.getc() != '\n')
        {
        }

        return TextType(terminal.Shown());
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(EchoingCharacterIODeviceTests)
    {};
#pragma GCC diagnostic pop

    TEST(EchoingCharacterIODeviceTests, TextIsReadAndEchoedAsTyped)
    {
        STRCMP_EQUAL("test wifi 192.168.0.50", Read("test wifi 192.168.0.50\n").c_str());
        STRCMP_EQUAL("a [O~@\tb\n", ShownFor("a [O~@\tb\n").c_str());
    }

    TEST(EchoingCharacterIODeviceTests, EitherBackspaceCharacterErases)
    {
        STRCMP_EQUAL("ab\x7F", Read("ab\x7F\n").c_str());
        STRCMP_EQUAL("ab\x7F", Read("ab\x08\n").c_str());
        STRCMP_EQUAL("ab\x08 \x08\n", ShownFor("ab\x7F\n").c_str());
        STRCMP_EQUAL("ab\x08 \x08\n", ShownFor("ab\x08\n").c_str());
    }

    TEST(EchoingCharacterIODeviceTests, KeysThatShowNothingAreDropped)
    {
        const minstd::string_view keys[] = {
            "\x1B[D", "\x1B[A", "\x1BOP", "\x1B[3~", "\x1B[1;5C", "\x1B[200~", "\x1B", "\x01", "\x03", "\x1B[D\x1B[D\x1B[C", "\x1B\x1B[D"};

        for (const minstd::string_view key : keys)
        {
            TextType typed("19");

            typed.append(key.data(), key.length());
            typed.push_back('2');
            typed.push_back('\n');

            STRCMP_EQUAL("192", Read(typed).c_str());
            STRCMP_EQUAL("192\n", ShownFor(typed).c_str());
        }
    }

    TEST(EchoingCharacterIODeviceTests, ControlCharactersCutASequenceShort)
    {
        STRCMP_EQUAL("ab", Read("ab\x1B[1\ncd\n").c_str());
        STRCMP_EQUAL("ab", Read("ab\x1BO\ncd\n").c_str());
        STRCMP_EQUAL("ab\x7F" "c", Read("ab\x1B[\x7F" "c\n").c_str());
        STRCMP_EQUAL("abcd", Read("ab\x1B[1\x1B[Dcd\n").c_str());
    }
}
