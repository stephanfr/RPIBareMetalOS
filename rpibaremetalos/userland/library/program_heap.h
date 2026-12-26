// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <__memory_resource/memory_resource.h>

//  A heap over one block of memory, for a program of one thread.  The OS's own heaps mask interrupts and read the core's id,
//      which EL0 can't.
//
//  Sizes round up to a power of two.  A freed block serves later requests of its size, and is never split or merged, so
//      memory that one size has used stays with it.  A block is aligned to its size, up to a page.

class ProgramHeap final : public minstd::pmr::memory_resource
{
private:
    static constexpr uint32_t SMALLEST_SHIFT = 5;
    static constexpr uint32_t SIZES = 24;
    static constexpr size_t MAX_ALIGNMENT = 4096;

    struct FreeBlock
    {
        FreeBlock *next_;
    };

public:
    static constexpr size_t LARGEST = size_t{1} << (SMALLEST_SHIFT + SIZES - 1);

    //  Empty until Use().  Constant, so other globals can refer to it whatever the order they are constructed in.

    constexpr ProgramHeap() = default;

    //  'memory' starts on a page.

    void Use(void *memory, size_t size)
    {
        next_ = reinterpret_cast<uintptr_t>(memory);
        end_ = next_ + size;
    }

    //  What no block has been made from yet.

    size_t Untouched() const
    {
        return end_ - next_;
    }

private:
    uintptr_t next_ = 0;
    uintptr_t end_ = 0;
    FreeBlock *free_[SIZES] = {};

    static size_t SizeOf(uint32_t index)
    {
        return size_t{1} << (SMALLEST_SHIFT + index);
    }

    static uint32_t IndexFor(size_t bytes, size_t alignment)
    {
        const size_t needed = (bytes > alignment) ? bytes : alignment;
        uint32_t index = 0;

        while (SizeOf(index) < needed)
        {
            index++;
        }

        return index;
    }

    void *do_allocate(size_t bytes, size_t alignment) override
    {
        if ((bytes > LARGEST) || (alignment > MAX_ALIGNMENT))
        {
            return nullptr;
        }

        const uint32_t index = IndexFor(bytes, alignment);

        if (FreeBlock *block = free_[index]; block != nullptr)
        {
            free_[index] = block->next_;
            return block;
        }

        const size_t size = SizeOf(index);
        const size_t boundary = (size < MAX_ALIGNMENT) ? size : MAX_ALIGNMENT;
        const uintptr_t start = (next_ + boundary - 1) & ~(boundary - 1);

        if ((start > end_) || (end_ - start < size))
        {
            return nullptr;
        }

        next_ = start + size;

        return reinterpret_cast<void *>(start);
    }

    void do_deallocate(void *memory, size_t bytes, size_t alignment) override
    {
        if (memory == nullptr)
        {
            return;
        }

        FreeBlock *block = static_cast<FreeBlock *>(memory);
        const uint32_t index = IndexFor(bytes, alignment);

        block->next_ = free_[index];
        free_[index] = block;
    }

    bool do_is_equal(const minstd::pmr::memory_resource &other) const noexcept override
    {
        return this == &other;
    }
};
