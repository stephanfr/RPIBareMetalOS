// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <CppUTest/TestHarness.h>

#include <stddef.h>
#include <stdint.h>

#include "bytes.h"

namespace minimalcrypto
{
    //  Bytes written as lower-case hex.

    class hex
    {
    public:
        hex(const char *text)
        {
            for (; (text[0] != 0) && (length_ < CAPACITY); text += 2)
            {
                bytes_[length_++] = static_cast<uint8_t>((digit(text[0]) << 4) | digit(text[1]));
            }
        }

        const uint8_t *data() const
        {
            return bytes_;
        }

        size_t length() const
        {
            return length_;
        }

        uint8_t &operator[](size_t index)
        {
            return bytes_[index];
        }

        byte_region region()
        {
            return byte_region(bytes_, length_);
        }

    private:
        static uint8_t digit(char c)
        {
            return static_cast<uint8_t>((c <= '9') ? c - '0' : c - 'a' + 10);
        }

        static constexpr size_t CAPACITY = 2048;

        uint8_t bytes_[CAPACITY];
        size_t length_ = 0;
    };

    template <typename BYTES>
    BYTES from_hex(const char *text)
    {
        return BYTES::from_bytes(hex(text)).value();
    }

} // namespace minimalcrypto

#define CHECK_BYTES(expected, bytes)                                                                       \
    do                                                                                                     \
    {                                                                                                      \
        const auto &bytes_ = (bytes);                                                                      \
        const minimalcrypto::byte_view view_(bytes_);                                                      \
        const minimalcrypto::hex expected_(expected);                                                      \
                                                                                                           \
        CHECK_EQUAL(expected_.length(), view_.length());                                                   \
        MEMCMP_EQUAL(expected_.data(), view_.data(), expected_.length());                                  \
    } while (0)

//  The same for a new secret, which only something with a name can expose.

#define CHECK_SECRET(expected, secret)           \
    do                                           \
    {                                            \
        const auto secret_ = (secret);           \
                                                 \
        CHECK_BYTES(expected, secret_.expose()); \
    } while (0)
