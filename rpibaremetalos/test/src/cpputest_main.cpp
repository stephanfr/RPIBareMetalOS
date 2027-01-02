// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <CppUTest/CommandLineTestRunner.h>

#include "os_config.h"
#include "heaps.h"
#include "__memory_resource/memory_heap_resource_adapter.h"
#include "single_block_memory_heap"

#include "platform/platform_sw_rngs.h"

#undef EOF
#include <pthread.h>
#include <stdio.h>

//  Stub out some of the synchronization functions

UUID GetCurrentTaskId(void)
{
    return UUID::GenerateUUID(UUID::Versions::RANDOM);
}

extern "C"
{
    void LockSpinLock(void *spinlock)
    {
    }

    void UnlockSpinLock(void *spinlock)
    {
    }
}

//  To initialize SW RNGs

extern void InitializeSWRandomNumberGenerators(MurmurHash64ASeed os_entity_hash_seed,
                                               minstd::xoroshiro128_plus_plus::seed_type xoroshiro_seed);

//
//  Define heaps and allocators for tests
//

#define TEST_STATIC_HEAP_SIZE BYTES_4M
#define TEST_DYNAMIC_HEAP_SIZE 256 * BYTES_1M

static char static_heap_buffer[TEST_STATIC_HEAP_SIZE];
static char dynamic_heap_buffer[TEST_DYNAMIC_HEAP_SIZE];

//  Default block alignment (alignof(max_align_t)).  A smaller one lets the heap's end drift off an
//      8-byte boundary, after which the resource adapter refuses every 8-aligned request.

minstd::single_block_memory_heap __os_static_heap_core(static_heap_buffer, TEST_STATIC_HEAP_SIZE);

minstd::single_block_memory_heap __os_dynamic_heap_core(dynamic_heap_buffer, TEST_DYNAMIC_HEAP_SIZE);

//  Any thread of a test may use the dynamic heap, as any task may the kernel's, but a single_block_memory_heap takes one caller at a time.

class LockedHeapResource : public minstd::pmr::memory_resource
{
public:
    explicit LockedHeapResource(minstd::memory_heap &heap)
        : heap_(heap)
    {
    }

private:
    void *do_allocate(size_t bytes, size_t alignment) override
    {
        pthread_mutex_lock(&lock_);
        void *const block = heap_.allocate(bytes, alignment);
        pthread_mutex_unlock(&lock_);

        return block;
    }

    void do_deallocate(void *block, size_t bytes, size_t alignment) override
    {
        pthread_mutex_lock(&lock_);
        heap_.deallocate(block, bytes, alignment);
        pthread_mutex_unlock(&lock_);
    }

    bool do_is_equal(memory_resource const &other) const noexcept override
    {
        return this == &other;
    }

    minstd::pmr::memory_heap_resource_adapter heap_;
    pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
};

minstd::pmr::memory_heap_resource_adapter __os_static_heap_resource_core(__os_static_heap_core);
LockedHeapResource __os_dynamic_heap_resource_core(__os_dynamic_heap_core);

minstd::pmr::memory_resource &__os_static_heap_resource = __os_static_heap_resource_core;
minstd::pmr::memory_resource &__os_dynamic_heap_resource = __os_dynamic_heap_resource_core;
minstd::pmr::memory_resource &__os_filesystem_cache_heap_resource = __os_dynamic_heap_resource;

dynamic_allocator<char> __dynamic_string_allocator;

//
//  putchar_ is required for the minimalstdio implementation of 'printf' to output characters.
//

extern "C" void putchar_(char c)
{
    putchar(c);
}

/*
typedef enum class LogLevel : uint32_t
{
    FATAL = 0,
    ERROR,
    WARNING,
    INFO,
    DEBUG_1,
    DEBUG_2,
    DEBUG_3,
    TRACE,

    ALL
} LogLevel;
*/

void __LogInternal(LogLevel log_level, const char *filename, int line_number, const char *function, const char *format, ...)
{
    //    va_list args;
    //    va_start(args, format);
    //    vprintf(format, args);
    //    va_end(args);
}

void __LogWithoutLineNumberInternal(LogLevel log_level, const char *filename, const char *function, const char *format, ...)
{
    //    va_list args;
    //    va_start(args, format);
    //    vprintf(format, args);
    //    va_end(args);
}

//
//  Main that invokes tests
//

int main(int argc, char **argv)
{
    //  Initialize the software RNGs - needed for UUIDs which are used everywhere.

    InitializeSWRandomNumberGenerators(MurmurHash64ASeed(1), minstd::xoroshiro128_plus_plus::seed_type(2, 3));

    //  Run the tests

    return CommandLineTestRunner::RunAllTests(argc, argv);
}
