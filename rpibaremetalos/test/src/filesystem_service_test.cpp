// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

//  The filesystem service's bookkeeping is pure; it compiles here as it is.

#include "../../userland/services/filesystem/file_path.h"
#include "../../userland/library/handle_table.h"
#include "../../userland/services/filesystem/service_state.h"
#include "../../userland/library/program_heap.h"

#include <memory>

#include "heaps.h"

namespace
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(HandleTableTests)
    {};

    TEST_GROUP(ServiceStateTests)
    {};

    TEST_GROUP(SplitPathTests)
    {};

    TEST_GROUP(ProgramHeapTests)
    {};
#pragma GCC diagnostic pop

    constexpr uint32_t INSTANCE = 0xABCD1234;
    constexpr uint32_t CLIENT = 7;
    constexpr uint32_t OTHER_CLIENT = 8;

    using Table = HandleTable<minstd::unique_ptr<int>, 4, 3>;

    int Code(handle_result_code code)
    {
        return static_cast<int>(code);
    }

    TEST(HandleTableTests, FindsWhatItsClientAdded)
    {
        Table table(INSTANCE);

        const auto first = table.Add(CLIENT, dynamic_new<int>(1));
        const auto second = table.Add(CLIENT, dynamic_new<int>(2));

        CHECK_TRUE(first.has_value() && second.has_value());
        CHECK_EQUAL(1, **table.Find(CLIENT, *first));
        CHECK_EQUAL(2, **table.Find(CLIENT, *second));
    }

    TEST(HandleTableTests, AHandleIsGoodOnlyForItsClient)
    {
        Table table(INSTANCE);
        const uint64_t handle = *table.Add(CLIENT, dynamic_new<int>(1));

        CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(table.Find(OTHER_CLIENT, handle).result_code()));
        CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(table.Remove(OTHER_CLIENT, handle)));
        CHECK_TRUE(table.Find(CLIENT, handle).has_value());
    }

    TEST(HandleTableTests, ARemovedHandleNeverNamesTheSlotsNextItem)
    {
        Table table(INSTANCE);
        const uint64_t old = *table.Add(CLIENT, dynamic_new<int>(1));

        CHECK_EQUAL(Code(handle_result_code::SUCCESS), Code(table.Remove(CLIENT, old)));
        CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(table.Remove(CLIENT, old)));

        const uint64_t next = *table.Add(CLIENT, dynamic_new<int>(2));

        CHECK(old != next);
        CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(table.Find(CLIENT, old).result_code()));
        CHECK_EQUAL(2, **table.Find(CLIENT, next));
    }

    TEST(HandleTableTests, AnotherInstancesHandleIsStale)
    {
        Table before(INSTANCE);
        Table after(INSTANCE + 1);
        const uint64_t handle = *before.Add(CLIENT, dynamic_new<int>(1));

        after.Add(CLIENT, dynamic_new<int>(2));

        CHECK_EQUAL(Code(handle_result_code::STALE_HANDLE), Code(after.Find(CLIENT, handle).result_code()));
    }

    TEST(HandleTableTests, HandlesOutOfRangeAreBad)
    {
        Table table(INSTANCE);

        for (uint64_t low : {0x0ULL, 0x3ULL, 0x4ULL, 0xFFULL, 0xFFFFFFFFULL})
        {
            CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(table.Find(CLIENT, (static_cast<uint64_t>(INSTANCE) << 32) | low).result_code()));
        }
    }

    TEST(HandleTableTests, LimitsEachClientAndTheWhole)
    {
        Table table(INSTANCE);

        for (int i = 0; i < 3; i++)
        {
            CHECK_TRUE(table.Add(CLIENT, dynamic_new<int>(i)).has_value());
        }

        CHECK_EQUAL(Code(handle_result_code::TOO_MANY), Code(table.Add(CLIENT, dynamic_new<int>(3)).result_code()));
        CHECK_TRUE(table.Add(OTHER_CLIENT, dynamic_new<int>(4)).has_value());
        CHECK_EQUAL(Code(handle_result_code::TOO_MANY), Code(table.Add(OTHER_CLIENT, dynamic_new<int>(5)).result_code()));
    }

    TEST(HandleTableTests, AnExitedClientsItemsGoAndOthersStay)
    {
        Table table(INSTANCE);
        const uint64_t gone = *table.Add(CLIENT, dynamic_new<int>(1));
        const uint64_t kept = *table.Add(OTHER_CLIENT, dynamic_new<int>(2));

        table.RemoveAllOf(CLIENT);

        CHECK_FALSE(table.Find(CLIENT, gone).has_value());
        CHECK_EQUAL(2, **table.Find(OTHER_CLIENT, kept));
    }

    //  'to' takes over everything but the items themselves, which 'make' gives.

    template <typename Make>
    void TakeOver(const Table &from, Table &to, Make make)
    {
        to.TakeOver(from.Instance());

        for (size_t i = 0; i < 4; i++)
        {
            to.Restore(i, from.RecordOf(i), from.RecordOf(i).used_ ? make(*from.ItemAt(i)) : minstd::unique_ptr<int>());
        }
    }

    TEST(HandleTableTests, HandlesStayGoodInTheTableThatTakesOver)
    {
        Table before(INSTANCE);
        Table after(INSTANCE + 1);

        const uint64_t closed = *before.Add(CLIENT, dynamic_new<int>(1));
        const uint64_t kept = *before.Add(OTHER_CLIENT, dynamic_new<int>(2));

        before.Remove(CLIENT, closed);
        TakeOver(before, after, [](int value) { return dynamic_new<int>(value * 10); });

        CHECK_EQUAL(20, **after.Find(OTHER_CLIENT, kept));
        CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(after.Find(CLIENT, kept).result_code()));
        CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(after.Find(CLIENT, closed).result_code()));
    }

    TEST(HandleTableTests, ATableThatTookOverNeverGivesAnOldHandleAgain)
    {
        Table before(INSTANCE);
        Table after(INSTANCE + 1);

        const uint64_t closed = *before.Add(CLIENT, dynamic_new<int>(1));

        before.Remove(CLIENT, closed);
        TakeOver(before, after, [](int value) { return dynamic_new<int>(value); });

        const uint64_t next = *after.Add(CLIENT, dynamic_new<int>(2));

        CHECK(closed != next);
        CHECK_EQUAL(Code(handle_result_code::BAD_HANDLE), Code(after.Find(CLIENT, closed).result_code()));
        CHECK_EQUAL(2, **after.Find(CLIENT, next));
    }

    using State = ServiceState<4>;

    State StateWithAFile()
    {
        State state = {};

        state.layout_ = State::LAYOUT;
        state.volumes_ = 1;
        state.slot_count_ = 4;
        state.slots_[2] = FileSlotState{.location_ = 5, .generation_ = HANDLE_GENERATION_MAX, .client_ = CLIENT, .volume_ = 0,
                                        .flags_ = FILESYSTEM_OPEN_FLAGS, .used_ = 1, .reserved_ = 0};

        return state;
    }

    TEST(ServiceStateTests, TakesAWholeTableOrASmallerOne)
    {
        State state = StateWithAFile();

        CHECK_TRUE(state.IsValid(sizeof(state)));

        state.slot_count_ = 3;
        CHECK_TRUE(state.IsValid(State::LengthFor(3)));

        state.slot_count_ = 0;
        CHECK_TRUE(state.IsValid(State::LengthFor(0)));
    }

    TEST(ServiceStateTests, RefusesAnotherLayoutOrLength)
    {
        State state = StateWithAFile();

        CHECK_FALSE(state.IsValid(0));
        CHECK_FALSE(state.IsValid(State::LengthFor(0)));
        CHECK_FALSE(state.IsValid(sizeof(state) - 1));

        state.slot_count_ = 5;
        CHECK_FALSE(state.IsValid(State::LengthFor(5)));

        state.slot_count_ = UINT32_MAX;
        CHECK_FALSE(state.IsValid(sizeof(state)));

        state = StateWithAFile();
        state.layout_ = State::LAYOUT + 1;
        CHECK_FALSE(state.IsValid(sizeof(state)));
    }

    TEST(ServiceStateTests, RefusesAnImpossibleSlot)
    {
        State state = StateWithAFile();
        state.slots_[2].volume_ = 1;
        CHECK_FALSE(state.IsValid(sizeof(state)));

        state = StateWithAFile();
        state.slots_[2].flags_ = FILESYSTEM_OPEN_FLAGS + 1;
        CHECK_FALSE(state.IsValid(sizeof(state)));

        state = StateWithAFile();
        state.slots_[0].generation_ = HANDLE_GENERATION_MAX + 1;
        CHECK_FALSE(state.IsValid(sizeof(state)));

        state = StateWithAFile();
        state.slots_[0].used_ = 2;
        CHECK_FALSE(state.IsValid(sizeof(state)));
    }

    TEST(SplitPathTests, SplitsAtTheLastSlash)
    {
        const auto in_root = SplitPath::From("/hello.bin");
        const auto deeper = SplitPath::From("/a/b/c.txt");

        CHECK_TRUE(in_root.has_value() && deeper.has_value());
        CHECK_TRUE((in_root->directory_ == "/") && (in_root->name_ == "hello.bin"));
        CHECK_TRUE((deeper->directory_ == "/a/b") && (deeper->name_ == "c.txt"));
    }

    TEST(SplitPathTests, FindsAControlCharacterAnywhereInAName)
    {
        CHECK_TRUE(HasControlCharacter(minstd::string_view("/a/..\0", 6)));
        CHECK_TRUE(HasControlCharacter(minstd::string_view("\0/a", 3)));
        CHECK_TRUE(HasControlCharacter(minstd::string_view("/a\x1F" "b")));

        CHECK_FALSE(HasControlCharacter(minstd::string_view("/a file/\xC3\xA9.txt")));
        CHECK_FALSE(HasControlCharacter(minstd::string_view()));
    }

    TEST(SplitPathTests, RefusesPathsThatNameNoFile)
    {
        CHECK_FALSE(SplitPath::From("").has_value());
        CHECK_FALSE(SplitPath::From("/").has_value());
        CHECK_FALSE(SplitPath::From("/drivers/").has_value());
        CHECK_FALSE(SplitPath::From("hello.bin").has_value());
    }

    alignas(4096) uint8_t arena[64 * 1024];

    TEST(ProgramHeapTests, BlocksAreAlignedAndApart)
    {
        ProgramHeap heap;
        heap.Use(arena, sizeof(arena));

        for (size_t size : {1u, 32u, 33u, 200u, 4096u, 5000u})
        {
            for (size_t alignment : {8u, 64u, 4096u})
            {
                uint8_t *block = static_cast<uint8_t *>(heap.allocate(size, alignment));

                CHECK_TRUE(block != nullptr);
                CHECK_EQUAL(0u, reinterpret_cast<uintptr_t>(block) % alignment);
                CHECK_TRUE((block >= arena) && (block + size <= arena + sizeof(arena)));

                heap.deallocate(block, size, alignment);
            }
        }

        uint8_t *first = static_cast<uint8_t *>(heap.allocate(100, 8));
        uint8_t *second = static_cast<uint8_t *>(heap.allocate(100, 8));

        CHECK_TRUE((first + 100 <= second) || (second + 100 <= first));
    }

    TEST(ProgramHeapTests, FreedBlocksServeTheirSizeAgain)
    {
        ProgramHeap heap;
        heap.Use(arena, sizeof(arena));

        heap.deallocate(heap.allocate(3000, 8), 3000, 8);

        const size_t untouched = heap.Untouched();

        for (uint32_t i = 0; i < 1000; i++)
        {
            void *block = heap.allocate(2100 + (i % 1900), 8);

            CHECK_TRUE(block != nullptr);
            heap.deallocate(block, 2100 + (i % 1900), 8);
        }

        CHECK_EQUAL(untouched, heap.Untouched());
    }

    TEST(ProgramHeapTests, GivesNothingWhenItIsFullOrAskedTooMuch)
    {
        ProgramHeap heap;
        heap.Use(arena, sizeof(arena));

        CHECK_TRUE(heap.allocate(sizeof(arena) + 1, 8) == nullptr);
        CHECK_TRUE(heap.allocate(SIZE_MAX, 8) == nullptr);
        CHECK_TRUE(heap.allocate(16, 8192) == nullptr);
        CHECK_TRUE(heap.allocate(sizeof(arena), 8) != nullptr);
        CHECK_TRUE(heap.allocate(1, 8) == nullptr);
    }
}
