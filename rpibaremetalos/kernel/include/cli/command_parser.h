// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <string_view>

#include "cli/cli_limits.h"

namespace cli
{
    class CommandParser
    {
    public:
        CommandParser() = default;
        CommandParser(const CommandParser &) = delete;
        CommandParser(CommandParser &&) = delete;

        ~CommandParser() = default;

        CommandParser &operator=(CommandParser &&) = delete;
        CommandParser &operator=(const CommandParser &) = delete;

        //  The line's first token, or null if it has none.  The parser keeps its own copy, cut to MAX_CLI_COMMAND_LENGTH.

        const char *ParseLine(minstd::string_view line);

        const char *CurrentToken() const
        {
            return current_token_;
        }

        const char *NextToken();

    private:
        constexpr static char TOKEN_DELIMITERS[] = " \t";
        constexpr static char TOKEN_LITERAL_DELIMITERS[] = "'\"";

        char input_[MAX_CLI_COMMAND_LENGTH + 1] = {};

        char *strtoklit_buffer_ = nullptr;

        char *current_token_ = nullptr;
    };
} // namespace cli
