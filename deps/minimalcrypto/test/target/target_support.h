// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  A program built by the bare-metal toolchain, as the library is, that qemu-aarch64 runs as if on Linux.

#include <stddef.h>
#include <stdint.h>

namespace target
{
    inline long system_call(long number, long first, long second, long third) noexcept
    {
        register long x8 __asm__("x8") = number;
        register long x0 __asm__("x0") = first;
        register long x1 __asm__("x1") = second;
        register long x2 __asm__("x2") = third;

        __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");

        return x0;
    }

    template <size_t SIZE>
    bool read(uint8_t (&bytes)[SIZE]) noexcept
    {
        return system_call(63, 0, reinterpret_cast<long>(bytes), SIZE) == static_cast<long>(SIZE);
    }

    template <size_t SIZE>
    void write(const char (&text)[SIZE]) noexcept
    {
        (void)system_call(64, 1, reinterpret_cast<long>(text), SIZE - 1);
    }

    [[noreturn]] inline void exit(int status) noexcept
    {
        (void)system_call(93, status, 0, 0);
        __builtin_unreachable();
    }
} // namespace target
