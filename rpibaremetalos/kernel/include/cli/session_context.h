// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <os_config.h>

#include <fixed_string>
#include <iostream>
#include <string_view>

namespace cli
{
    struct CLISessionContext
    {
        CLISessionContext() = delete;
        CLISessionContext(const CLISessionContext &) = delete;
        CLISessionContext(CLISessionContext &&) = delete;

        explicit CLISessionContext(minstd::ostream<char> &output_stream)
            : output_stream_(output_stream)
        {
        }

        ~CLISessionContext()
        {
        }

        CLISessionContext &operator=(const CLISessionContext &) = delete;
        CLISessionContext &operator=(CLISessionContext &&) = delete;

        CLISessionContext &operator<<(const minstd::string &str)
        {
            output_stream_ << str;
            return *this;
        }

        CLISessionContext &operator<<(const char *str)
        {
            output_stream_ << str;
            return *this;
        }

        minstd::ostream<char> &output_stream_;
    };
} // namespace cli
