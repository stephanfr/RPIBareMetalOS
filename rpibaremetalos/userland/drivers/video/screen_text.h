// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  The characters on a text screen, which scrolls as a line is added at its end.  Nothing here takes long: a scroll clears one
//      row.

template <uint32_t MAX_COLUMNS, uint32_t MAX_ROWS>
class ScreenText
{
public:
    ScreenText(uint32_t columns, uint32_t rows)
        : columns_((columns < MAX_COLUMNS) ? columns : MAX_COLUMNS),
          rows_((rows < MAX_ROWS) ? rows : MAX_ROWS)
    {
        for (uint32_t row = 0; row < rows_; row++)
        {
            ClearRow(row);
        }
    }

    ScreenText(const ScreenText &) = delete;
    ScreenText &operator=(const ScreenText &) = delete;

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
        if ((columns_ == 0) || (rows_ == 0))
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
            text_[Place(row_)][column_] = (static_cast<uint8_t>(c) < 128) ? c : '?';

            if (++column_ == columns_)
            {
                NextRow();
            }
        }
    }

    //  From the top left.  A space for a place that isn't on the screen.

    char At(uint32_t column, uint32_t row) const
    {
        return ((column < columns_) && (row < rows_)) ? text_[Place(row)][column] : ' ';
    }

private:
    const uint32_t columns_;
    const uint32_t rows_;

    uint32_t top_ = 0;                      //  where the screen's first row is
    uint32_t column_ = 0;
    uint32_t row_ = 0;

    char text_[MAX_ROWS][MAX_COLUMNS];      //  rows in a ring

    uint32_t Place(uint32_t row) const
    {
        return (top_ + row) % rows_;
    }

    void ClearRow(uint32_t row)
    {
        for (char &c : text_[Place(row)])
        {
            c = ' ';
        }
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
