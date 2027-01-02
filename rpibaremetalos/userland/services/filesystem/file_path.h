// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>

#include <optional>
#include <string_view>

//  FAT has no names with these, and the library takes a NUL as a name's end.

constexpr bool HasControlCharacter(minstd::string_view text)
{
    for (size_t i = 0; i < text.length(); i++)
    {
        if (static_cast<unsigned char>(text[i]) < ' ')
        {
            return true;
        }
    }

    return false;
}

//  An absolute path's directory and the last name in it.

struct SplitPath
{
    minstd::string_view directory_;
    minstd::string_view name_;

    //  Empty if 'path' isn't absolute or ends in '/'.

    static constexpr minstd::optional<SplitPath> From(minstd::string_view path)
    {
        if (path.empty() || (path[0] != '/'))
        {
            return minstd::nullopt;
        }

        size_t last = 0;

        for (size_t i = 0; i < path.length(); i++)
        {
            if (path[i] == '/')
            {
                last = i;
            }
        }

        if (last + 1 == path.length())
        {
            return minstd::nullopt;
        }

        return SplitPath{.directory_ = path.substr(0, (last == 0) ? 1 : last), .name_ = path.substr(last + 1)};
    }
};
