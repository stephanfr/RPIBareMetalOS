// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <string.h>

#include <algorithm>
#include <fixed_string>
#include <string_view>

#include "card_volume.h"
#include "cli/cli_limits.h"
#include "filesystem.h"
#include "os_config.h"
#include "system_calls.h"

//  What one command leaves for the next, and where their output goes.

class Session
{
public:
    using path_type = minstd::fixed_string<MAX_FILESYSTEM_PATH_LENGTH>;

    CardVolume volume_ = CardVolume(FILESYSTEM_BOOT_VOLUME);
    path_type directory_ = path_type("/");

    //  Text of at most WRITE_MAX characters comes out in one piece, whatever else writes to the console.

    Session &operator<<(minstd::string_view text)
    {
        char piece[WRITE_MAX + 1];

        for (size_t start = 0; start < text.length(); start += WRITE_MAX)
        {
            const size_t length = minstd::min<size_t>(text.length() - start, WRITE_MAX);

            memcpy(piece, text.data() + start, length);
            piece[length] = '\0';
            sc_Write(piece);
        }

        return *this;
    }

    //  'name' in the current directory.

    path_type PathTo(minstd::string_view name) const
    {
        path_type path = directory_;

        if (path != "/")
        {
            path += "/";
        }

        path.append(name.data(), name.length());

        return path;
    }

private:
    static constexpr size_t WRITE_MAX = 512;
};

//  For a command to format its lines in.

using line_buffer = minstd::fixed_string<MAX_CLI_COMMAND_LENGTH>;
