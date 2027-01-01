// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  What the OS's libraries expect of the program they are linked into: heaps, logging, random numbers and C++'s last needs.
//      Its driver record's max_heap_ is the heap they get.

#include <stdarg.h>

#include <minimalcstdlib.h>
#include <minimalstdio.h>
#include <random>

#include "devices/log.h"
#include "heaps.h"
#include "services/murmur_hash.h"

#include "program_heap.h"
#include "start_information.h"
#include "system_calls.h"
#include "user_address_space.h"

namespace
{
    constexpr size_t PAGE_SIZE = 4096;

    constinit ProgramHeap heap;

    //  All the heap the program's driver record allows.  Every page is touched now, so memory running short ends the program here, where it is retried, and not in the middle
    //      of a client's request.

    __attribute__((constructor(101))) void CreateHeap()
    {
        const uint64_t size = reinterpret_cast<const StartInformation *>(S_USER_START_BASE)->heap_limit_;
        const unsigned long memory = sc_Malloc(size);

        if (static_cast<long>(memory) <= 0)
        {
            sc_Write("EL0: no memory for the program's heap\n");
            sc_Exit();
        }

        for (size_t offset = 0; offset < size; offset += PAGE_SIZE)
        {
            *reinterpret_cast<volatile uint8_t *>(memory + offset) = 0;
        }

        heap.Use(reinterpret_cast<void *>(memory), size);
    }

    //  The kernel's random bytes for this start.

    uint64_t StartRandom(uint32_t index)
    {
        const StartInformation &start = *reinterpret_cast<const StartInformation *>(S_USER_START_BASE);
        uint64_t value = 0;

        for (uint32_t i = 0; i < sizeof(value); i++)
        {
            value = (value << 8) | start.random_[(index * sizeof(value)) + i];
        }

        return value;
    }

    void WriteLog(LogLevel level, const char *function, const char *format, va_list arguments)
    {
        if (level > LogLevel::WARNING)
        {
            return;
        }

        char text[256];

        vsnprintf(text, sizeof(text), format, arguments);

        sc_Write((level == LogLevel::WARNING) ? "WARNING  " : "ERROR    ");
        sc_Write(function);
        sc_Write(" - ");
        sc_Write(text);
    }
} // namespace

constinit minstd::pmr::memory_resource &__os_dynamic_heap_resource = heap;
constinit minstd::pmr::memory_resource &__os_static_heap_resource = heap;
constinit minstd::pmr::memory_resource &__os_filesystem_cache_heap_resource = heap;

__attribute__((init_priority(102))) dynamic_allocator<char> __dynamic_string_allocator;

minstd::xoroshiro128_plus_plus &GetGeneralRNG()
{
    static minstd::xoroshiro128_plus_plus rng(minstd::xoroshiro128_plus_plus::seed_type(StartRandom(0), StartRandom(1)));

    return rng;
}

MurmurHash64ASeed GetOSEntityHashSeed()
{
    return MurmurHash64ASeed{StartRandom(2)};
}

void __LogInternal(LogLevel log_level, const char *, int, const char *function, const char *format, ...)
{
    va_list arguments;

    va_start(arguments, format);
    WriteLog(log_level, function, format, arguments);
    va_end(arguments);
}

void __LogWithoutLineNumberInternal(LogLevel log_level, const char *, const char *function, const char *format, ...)
{
    va_list arguments;

    va_start(arguments, format);
    WriteLog(log_level, function, format, arguments);
    va_end(arguments);
}

extern "C"
{
    void *__dso_handle = nullptr;

    //  A program's globals are never destroyed: it exits with them.

    int __cxa_atexit(void (*)(void *), void *, void *)
    {
        return 0;
    }

    int atexit(void (*)())
    {
        return 0;
    }

    void __assert(const char *message, const char *, int)
    {
        sc_Write("EL0: assertion failed: ");
        sc_Write(message);
        sc_Write("\n");
        sc_Exit();
    }

    void putchar_(char character)
    {
        const char text[2] = {character, '\0'};

        sc_Write(text);
    }
}
