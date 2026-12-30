// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "../../userland/services/cli/line_editor.h"

namespace
{
    using TextType = minstd::fixed_string<128>;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(LineEditorTests)
    {
        static constexpr size_t MAX_LENGTH = 32;

        LineEditor<MAX_LENGTH> editor;
        TextType shown;

        //  How many lines ended.  The editor starts afresh for each call.

        uint32_t Type(minstd::string_view typed)
        {
            uint32_t ended = 0;

            editor.Clear();
            shown.clear();

            for (size_t i = 0; i < typed.length(); i++)
            {
                const auto result = editor.Type(typed[i]);

                shown.append(result.echo_.data(), result.echo_.length());
                ended += result.line_ended_ ? 1 : 0;
            }

            return ended;
        }

        void CheckLine(const char *line, const char *echo, minstd::string_view typed)
        {
            CHECK_EQUAL(1u, Type(typed));
            STRCMP_EQUAL(line, editor.Line().c_str());
            STRCMP_EQUAL(echo, shown.c_str());
        }
    };
#pragma GCC diagnostic pop

    TEST(LineEditorTests, TextIsKeptAndEchoedAsTyped)
    {
        CheckLine("test wifi 192.168.0.50", "test wifi 192.168.0.50\n", "test wifi 192.168.0.50\n");
        CheckLine("a [O~@\tb\xC3\xA9", "a [O~@\tb\xC3\xA9\n", "a [O~@\tb\xC3\xA9\n");
    }

    TEST(LineEditorTests, EitherLineEndEndsTheLine)
    {
        CheckLine("ab", "ab\n", "ab\r");
        CheckLine("", "\n", "\n");
        CHECK_EQUAL(0u, Type("ab"));
    }

    TEST(LineEditorTests, EitherBackspaceCharacterErases)
    {
        CheckLine("ac", "ab\x08 \x08" "c\n", "ab\x7F" "c\n");
        CheckLine("ac", "ab\x08 \x08" "c\n", "ab\x08" "c\n");
    }

    TEST(LineEditorTests, NothingIsErasedBeforeTheLinesStart)
    {
        CheckLine("b", "a\x08 \x08" "b\n", "\x7F" "a\x7F\x7F\x08" "b\n");
    }

    TEST(LineEditorTests, KeysThatShowNothingAreDropped)
    {
        const minstd::string_view keys[] = {
            "\x1B[D", "\x1B[A", "\x1BOP", "\x1B[3~", "\x1B[1;5C", "\x1B[200~", "\x1B", "\x01", "\x03", "\x1B[D\x1B[D\x1B[C", "\x1B\x1B[D"};

        for (const minstd::string_view key : keys)
        {
            TextType typed("19");

            typed.append(key.data(), key.length());
            typed.push_back('2');
            typed.push_back('\n');

            CheckLine("192", "192\n", typed);
        }
    }

    TEST(LineEditorTests, ControlCharactersCutASequenceShort)
    {
        CheckLine("ab", "ab\n", "ab\x1B[1\n");
        CheckLine("ab", "ab\n", "ab\x1BO\n");
        CheckLine("ac", "ab\x08 \x08" "c\n", "ab\x1B[\x7F" "c\n");
        CheckLine("abcd", "abcd\n", "ab\x1B[1\x1B[Dcd\n");
    }

    TEST(LineEditorTests, WhatDoesNotFitIsNeitherKeptNorShown)
    {
        TextType typed;

        for (size_t i = 0; i < MAX_LENGTH; i++)
        {
            typed.push_back('x');
        }

        const TextType full(typed);

        typed.push_back('y');
        typed.push_back('\n');

        TextType echo(full);

        echo.push_back('\n');

        CheckLine(full.c_str(), echo.c_str(), typed);
    }
}
