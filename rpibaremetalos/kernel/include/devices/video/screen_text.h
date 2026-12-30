// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <buffer>
#include <memory_resource>
#include <string_view>

//  The characters on a text screen, which scrolls as a line is added at its end.  Nothing here takes long: a scroll clears one
//      row.  Not locked.

class ScreenText
{
public:
    ScreenText(minstd::pmr::memory_resource &resource, uint32_t columns, uint32_t rows)
        : text_(resource, static_cast<size_t>(columns) * rows),
          columns_(columns),
          rows_(rows)
    {
        for (uint32_t row = 0; row < rows_; row++)
        {
            ClearRow(row);
        }
    }

    uint32_t Columns() const
    {
        return columns_;
    }

    uint32_t Rows() const
    {
        return rows_;
    }

    void Put(char c)
    {
        if (text_.buffer_size() == 0)
        {
            return;
        }

        switch (c)
        {
        case '\n':
            NextRow();
            break;

        case '\r':
            column_ = 0;
            break;

        case '\b':
            column_ -= (column_ > 0) ? 1 : 0;
            break;

        default:
            text_.data()[Start(row_) + column_] = (static_cast<uint8_t>(c) < 128) ? c : '?';

            if (++column_ == columns_)
            {
                NextRow();
            }
        }
    }

    //  From the top.  Good until the next Put().

    minstd::string_view Row(uint32_t row) const
    {
        return (row < rows_) ? minstd::string_view(text_.data() + Start(row), columns_) : minstd::string_view();
    }

private:
    minstd::heap_buffer<char> text_;        //  rows in a ring
    const uint32_t columns_;
    const uint32_t rows_;

    uint32_t top_ = 0;                      //  where the screen's first row is
    uint32_t column_ = 0;
    uint32_t row_ = 0;

    size_t Start(uint32_t row) const
    {
        return static_cast<size_t>((top_ + row) % rows_) * columns_;
    }

    void ClearRow(uint32_t row)
    {
        memset(text_.data() + Start(row), ' ', columns_);
    }

    void NextRow()
    {
        column_ = 0;

        if (row_ + 1 < rows_)
        {
            row_++;
            return;
        }

        top_ = (top_ + 1) % rows_;
        ClearRow(row_);
    }
};
