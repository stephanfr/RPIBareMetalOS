// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <array>
#include <concepts>
#include <result>

#include "secrecy.h"

namespace minimalcrypto
{
    //  Another library's view of bytes, such as minimaltcpip's.

    template <typename T>
    concept contiguous_bytes = requires(const T &bytes) {
        { bytes.data() } -> minstd::same_as<const uint8_t *>;
        { bytes.length() } -> minstd::same_as<size_t>;
    };

    //  Bytes someone else owns, read-only, which must outlive the view.  Every read is bounds-checked: past the end it
    //      gives zeros, never the bytes beyond, and a subview past the end is empty.

    class byte_view
    {
    public:
        constexpr byte_view() noexcept = default;

        //  Bytes from outside the library: a device's ring, an image in memory or a C structure.

        constexpr byte_view(const uint8_t *data, size_t length) noexcept
            : data_((length == 0) ? nullptr : data),
              length_((data == nullptr) ? 0 : length)
        {
        }

        template <size_t LENGTH>
        constexpr byte_view(const uint8_t (&bytes)[LENGTH]) noexcept
            : data_(bytes),
              length_(LENGTH)
        {
        }

        template <size_t LENGTH>
        constexpr byte_view(const minstd::array<uint8_t, LENGTH> &bytes) noexcept
            : data_(bytes.data()),
              length_(LENGTH)
        {
        }

        template <contiguous_bytes BYTES>
            requires(!minstd::same_as<BYTES, byte_view>)
        constexpr byte_view(const BYTES &bytes) noexcept
            : byte_view(bytes.data(), bytes.length())
        {
        }

        //  For copying out to something outside the library; null when empty.

        constexpr const uint8_t *data() const noexcept
        {
            return data_;
        }

        constexpr size_t length() const noexcept
        {
            return length_;
        }

        constexpr bool empty() const noexcept
        {
            return length_ == 0;
        }

        constexpr uint8_t operator[](size_t index) const noexcept
        {
            return (index < length_) ? data_[index] : 0;
        }

        //  Whole words, at any alignment.  One that runs past the end is 0.

        constexpr uint32_t be32(size_t offset) const noexcept
        {
            return has(offset, 4) ? (static_cast<uint32_t>(data_[offset]) << 24) | (static_cast<uint32_t>(data_[offset + 1]) << 16) |
                                        (static_cast<uint32_t>(data_[offset + 2]) << 8) | data_[offset + 3]
                                  : 0;
        }

        constexpr uint64_t be64(size_t offset) const noexcept
        {
            return has(offset, 8) ? (static_cast<uint64_t>(be32(offset)) << 32) | be32(offset + 4) : 0;
        }

        constexpr uint32_t le32(size_t offset) const noexcept
        {
            return has(offset, 4) ? data_[offset] | (static_cast<uint32_t>(data_[offset + 1]) << 8) |
                                        (static_cast<uint32_t>(data_[offset + 2]) << 16) | (static_cast<uint32_t>(data_[offset + 3]) << 24)
                                  : 0;
        }

        constexpr uint64_t le64(size_t offset) const noexcept
        {
            return has(offset, 8) ? le32(offset) | (static_cast<uint64_t>(le32(offset + 4)) << 32) : 0;
        }

        constexpr byte_view first(size_t length) const noexcept
        {
            return byte_view(data_, minstd::min(length, length_));
        }

        //  At most 'length' bytes from 'offset'.

        constexpr byte_view subview(size_t offset, size_t length = SIZE_MAX) const noexcept
        {
            return (offset < length_) ? byte_view(data_ + offset, minstd::min(length, length_ - offset)) : byte_view();
        }

    private:
        constexpr bool has(size_t offset, size_t size) const noexcept
        {
            return (offset < length_) && (length_ - offset >= size);
        }

        const uint8_t *data_ = nullptr;
        size_t length_ = 0;
    };

    //  Bytes someone else owns, to change in place, which must outlive the region.  Nothing is written outside it.

    class byte_region
    {
    public:
        constexpr byte_region() noexcept = default;

        constexpr byte_region(uint8_t *data, size_t length) noexcept
            : data_((length == 0) ? nullptr : data),
              length_((data == nullptr) ? 0 : length)
        {
        }

        template <size_t LENGTH>
        constexpr explicit byte_region(uint8_t (&bytes)[LENGTH]) noexcept
            : data_(bytes),
              length_(LENGTH)
        {
        }

        template <size_t LENGTH>
        constexpr explicit byte_region(minstd::array<uint8_t, LENGTH> &bytes) noexcept
            : data_(bytes.data()),
              length_(LENGTH)
        {
        }

        constexpr size_t length() const noexcept
        {
            return length_;
        }

        constexpr byte_view view() const noexcept
        {
            return byte_view(data_, length_);
        }

        constexpr byte_region subregion(size_t offset, size_t length = SIZE_MAX) const noexcept
        {
            return (offset < length_) ? byte_region(data_ + offset, minstd::min(length, length_ - offset)) : byte_region();
        }

        //  As much of 'bytes' as fits.

        constexpr void put(byte_view bytes) const noexcept
        {
            const size_t count = minstd::min(length_, bytes.length());

            for (size_t i = 0; i < count; i++)
            {
                data_[i] = bytes.data()[i];
            }
        }

        constexpr void exclusive_or(byte_view bytes) const noexcept
        {
            const size_t count = minstd::min(length_, bytes.length());

            for (size_t i = 0; i < count; i++)
            {
                data_[i] ^= bytes.data()[i];
            }
        }

        //  Zeros it.  The compiler can't drop it, even when the bytes are never used again.

        void clear() const noexcept
        {
            for (size_t i = 0; i < length_; i++)
            {
                data_[i] = 0;
            }

            __asm__ volatile("" : : "r"(data_) : "memory");
        }

    private:
        uint8_t *data_ = nullptr;
        size_t length_ = 0;
    };

    enum class bytes_result_code : uint32_t
    {
        SUCCESS = 0,
        WRONG_LENGTH,
    };

    //  A value anyone may see, such as a public key or a digest.  PURPOSE makes each kind a type of its own, which
    //      converts to no other.

    template <size_t LENGTH, typename PURPOSE>
    class public_bytes
    {
    public:
        static constexpr size_t SIZE = LENGTH;

        using array_type = minstd::array<uint8_t, SIZE>;
        using bytes_result = minstd::value_result<bytes_result_code, public_bytes>;

        constexpr explicit public_bytes(const array_type &bytes) noexcept
        {
            byte_region(bytes_).put(bytes);
        }

        constexpr explicit public_bytes(const uint8_t (&bytes)[SIZE]) noexcept
        {
            byte_region(bytes_).put(bytes);
        }

        static bytes_result from_bytes(byte_view bytes) noexcept
        {
            if (bytes.length() != SIZE)
            {
                return minstd::unexpected(bytes_result_code::WRONG_LENGTH);
            }

            return public_bytes(bytes);
        }

        constexpr const uint8_t *data() const noexcept
        {
            return bytes_.data();
        }

        constexpr size_t length() const noexcept
        {
            return SIZE;
        }

        constexpr byte_view view() const & noexcept
        {
            return byte_view(bytes_);
        }

        constexpr byte_view view() const && = delete;

        //  Takes as long wherever they differ, so a forger can't find an authentication tag a byte at a time.

        bool operator==(const public_bytes &other) const noexcept
        {
            uint32_t difference = 0;

            for (size_t i = 0; i < SIZE; i++)
            {
                difference |= static_cast<uint32_t>(bytes_[i] ^ other.bytes_[i]);
            }

            //  Whether they match is public, but not where they differ.

            bool same = opaque(difference) == 0;
            declassify(same);

            return same;
        }

    private:
        constexpr explicit public_bytes(byte_view bytes) noexcept
        {
            byte_region(bytes_).put(bytes);
        }

        //  Aligned, or the compiler calls memcpy to copy it, which EL2 and EL3 don't have.

        alignas(uint64_t) array_type bytes_;
    };
} // namespace minimalcrypto
