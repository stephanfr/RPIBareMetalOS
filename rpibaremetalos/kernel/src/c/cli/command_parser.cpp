// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/command_parser.h"

#include <string.h>

#include <algorithm>

namespace cli
{
    const char *CommandParser::ParseLine(minstd::string_view line)
    {
        const size_t length = minstd::min<size_t>(line.length(), MAX_CLI_COMMAND_LENGTH);

        memcpy(input_, line.data(), length);
        input_[length] = '\0';
        strtoklit_buffer_ = nullptr;

        //  Return the first token

        current_token_ = strtoklit(input_, TOKEN_DELIMITERS, TOKEN_LITERAL_DELIMITERS, &strtoklit_buffer_);

        return current_token_;
    }

    const char *CommandParser::NextToken()
    {
        //  Move forward to the next token

        current_token_ = strtoklit(nullptr, TOKEN_DELIMITERS, TOKEN_LITERAL_DELIMITERS, &strtoklit_buffer_);

        return current_token_;
    }

} //  namespace cli
