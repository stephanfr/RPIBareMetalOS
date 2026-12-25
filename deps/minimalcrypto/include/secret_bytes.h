// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <result>
#include <type_traits>

#include "bytes.h"

namespace minimalcrypto
{
    //  Zeros the object itself.  The compiler can't drop it, even when the object is never used again.

    template <typename T>
        requires minstd::is_trivially_copyable_v<T>
    inline void wipe(T &object) noexcept
    {
        byte_region(reinterpret_cast<uint8_t *>(&object), sizeof(T)).clear();
    }

    //  A value only its holder may know.  It can't be copied or compared, only its holder can turn it into bytes, with
    //      expose(), and it is wiped when it is destroyed or moved from.  PURPOSE makes each kind a type of its own.

    template <size_t LENGTH, typename PURPOSE>
    class secret_bytes
    {
    public:
        static constexpr size_t SIZE = LENGTH;

        using array_type = minstd::array<uint8_t, SIZE>;
        using bytes_result = minstd::value_result<bytes_result_code, secret_bytes>;

        //  The caller still has to wipe 'bytes'.

        explicit secret_bytes(const array_type &bytes) noexcept
        {
            byte_region(bytes_).put(bytes);
        }

        explicit secret_bytes(const uint8_t (&bytes)[SIZE]) noexcept
        {
            byte_region(bytes_).put(bytes);
        }

        //  The same secret put to another purpose, as a derived key is made of a digest.

        template <typename OTHER_PURPOSE>
        explicit secret_bytes(const secret_bytes<LENGTH, OTHER_PURPOSE> &other) noexcept
        {
            byte_region(bytes_).put(other.expose());
        }

        static bytes_result from_bytes(byte_view bytes) noexcept
        {
            if (bytes.length() != SIZE)
            {
                return minstd::unexpected(bytes_result_code::WRONG_LENGTH);
            }

            return secret_bytes(bytes);
        }

        secret_bytes(const secret_bytes &) = delete;
        secret_bytes &operator=(const secret_bytes &) = delete;

        secret_bytes(secret_bytes &&other) noexcept
        {
            byte_region(bytes_).put(other.bytes_);
            wipe(other.bytes_);
        }

        secret_bytes &operator=(secret_bytes &&other) noexcept
        {
            if (this != &other)
            {
                byte_region(bytes_).put(other.bytes_);
                wipe(other.bytes_);
            }

            return *this;
        }

        ~secret_bytes()
        {
            wipe(bytes_);
        }

        //  What takes these bytes must neither branch on them nor keep them.

        byte_view expose() const & noexcept
        {
            return byte_view(bytes_);
        }

        byte_view expose() const && = delete;

    private:
        explicit secret_bytes(byte_view bytes) noexcept
        {
            byte_region(bytes_).put(bytes);
        }

        alignas(uint64_t) array_type bytes_;
    };
} // namespace minimalcrypto
