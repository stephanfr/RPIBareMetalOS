// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include <pthread.h>
#include <stdint.h>

#include "task/append_only_list.h"

namespace
{
    constexpr uint32_t NUMBER_COUNT = 200;
    constexpr uint32_t NUMBER_THREADS = 4;
    constexpr uint32_t NUMBER_NONE = UINT32_MAX;

    //  Every task adds the same numbers, in another of these orders: each is co-prime with NUMBER_COUNT, so each
    //      walks through all of them once.

    constexpr uint32_t NUMBER_STEPS[NUMBER_THREADS] = {1, 3, 7, 9};

    struct Number
    {
        explicit Number(uint32_t number)
            : number_(number)
        {
        }

        uint32_t number_;
    };

    //  Neither copied nor moved: it is written once where it lies, and stays there.

    class Sealed
    {
    public:
        explicit Sealed(uint32_t value)
            : value_(value)
        {
        }

        Sealed(const Sealed &) = delete;
        Sealed &operator=(const Sealed &) = delete;
        Sealed(Sealed &&) = delete;
        Sealed &operator=(Sealed &&) = delete;

        uint32_t Value() const
        {
            return value_;
        }

    private:
        uint32_t value_;
    };

    template <typename T>
    bool Present(const minstd::optional<T> &value)
    {
        return value ? true : false;
    }

    struct NumberThread
    {
        AppendOnlyList<Number> *list_;
        uint32_t step_;
        uint32_t index_of_[NUMBER_COUNT];
        uint32_t unfound_;
    };

    //  Adds all of them, in its own order, and keeps the index it was given for each.

    void *number_task_worker(void *raw_arg)
    {
        NumberThread *task = static_cast<NumberThread *>(raw_arg);

        for (uint32_t round = 0; round < NUMBER_COUNT; round++)
        {
            const uint32_t number = (round * task->step_) % NUMBER_COUNT;

            const auto entry = task->list_->FindOrAppend([number](const Number &other) { return other.number_ == number; }, number);

            if (!entry)
            {
                task->unfound_++;
                continue;
            }

            task->index_of_[number] = entry->index_;
        }

        return nullptr;
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(AppendOnlyListTests)
    {};
#pragma GCC diagnostic pop

    TEST(AppendOnlyListTests, AppendedElementsAreGivenIndicesInTurn)
    {
        AppendOnlyList<Number> numbers;

        CHECK_EQUAL(0u, numbers.Size());

        for (uint32_t number = 0; number < 5; number++)
        {
            const auto entry = numbers.Append(number);

            CHECK_TRUE(Present(entry));

            if (entry)
            {
                CHECK_EQUAL(number, entry->index_);
                CHECK_EQUAL(number, entry->value_.get().number_);
            }
        }

        CHECK_EQUAL(5u, numbers.Size());
    }

    TEST(AppendOnlyListTests, FindOrAppendFindsWhatIsAlreadyThereAndAddsNoSecond)
    {
        AppendOnlyList<Number> numbers;

        const auto first = numbers.FindOrAppend([](const Number &other) { return other.number_ == 3u; }, 3u);

        CHECK_TRUE(Present(first));

        if (first)
        {
            CHECK_EQUAL(0u, first->index_);
            CHECK_EQUAL(3u, first->value_.get().number_);
        }

        //  Another task asks for the same one, with other arguments to build it from.

        const auto again = numbers.FindOrAppend([](const Number &other) { return other.number_ == 3u; }, 99u);

        CHECK_TRUE(Present(again));

        if (again)
        {
            CHECK_EQUAL(0u, again->index_);
            CHECK_EQUAL(3u, again->value_.get().number_);
        }

        CHECK_EQUAL(1u, numbers.Size());

        //  One that is not there is appended after it.

        const auto other = numbers.FindOrAppend([](const Number &) { return false; }, 4u);

        CHECK_TRUE(Present(other));

        if (other)
        {
            CHECK_EQUAL(1u, other->index_);
            CHECK_EQUAL(4u, other->value_.get().number_);
        }

        CHECK_EQUAL(2u, numbers.Size());
    }

    TEST(AppendOnlyListTests, AtGivesTheElementOrNothing)
    {
        AppendOnlyList<Number> numbers;

        CHECK_FALSE(Present(numbers.At(0)));

        for (uint32_t number = 0; number < 3; number++)
        {
            CHECK_TRUE(Present(numbers.Append(number)));
        }

        for (uint32_t number = 0; number < 3; number++)
        {
            const auto found = numbers.At(number);

            CHECK_TRUE(Present(found));

            if (found)
            {
                CHECK_EQUAL(number, (*found).get().number_);
            }
        }

        CHECK_FALSE(Present(numbers.At(3)));
        CHECK_FALSE(Present(numbers.At(100)));
    }

    TEST(AppendOnlyListTests, ForEachGoesInTurnUntilItIsToldToStop)
    {
        AppendOnlyList<Number> numbers;

        for (uint32_t number = 0; number < 4; number++)
        {
            CHECK_TRUE(Present(numbers.Append(number)));
        }

        uint32_t seen = 0;

        CHECK_TRUE(numbers.ForEach([&seen](uint32_t at, Number &value)
                                   {
                                       CHECK_EQUAL(seen, at);
                                       CHECK_EQUAL(seen, value.number_);
                                       seen++;

                                       return true;
                                   }));

        CHECK_EQUAL(4u, seen);

        //  What it stopped at, it does not go on past.

        uint32_t before_stop = 0;

        CHECK_FALSE(numbers.ForEach([&before_stop](uint32_t at, Number &)
                                    {
                                        before_stop++;

                                        return at != 2u;
                                    }));

        CHECK_EQUAL(3u, before_stop);
    }

    TEST(AppendOnlyListTests, WhatWasFoundStaysGoodWhileMoreAreAdded)
    {
        AppendOnlyList<Number> numbers;

        const auto first = numbers.FindOrAppend([](const Number &other) { return other.number_ == 1u; }, 1u);

        CHECK_TRUE(Present(first));

        if (!first)
        {
            FAIL("there was no memory for the first one");
        }

        Number &held = first->value_.get();

        for (uint32_t number = 2; number < 12; number++)
        {
            CHECK_TRUE(Present(numbers.Append(number)));
        }

        CHECK_EQUAL(11u, numbers.Size());
        CHECK_EQUAL(0u, first->index_);
        CHECK_EQUAL(1u, held.number_);

        const auto found = numbers.At(first->index_);

        CHECK_TRUE(Present(found));

        if (found)
        {
            POINTERS_EQUAL(&held, &(*found).get());
        }
    }

    TEST(AppendOnlyListTests, AnElementThatIsNeitherCopiedNorMovedIsHeld)
    {
        AppendOnlyList<Sealed> sealed;

        const auto first = sealed.Append(7u);

        CHECK_TRUE(Present(first));

        if (first)
        {
            CHECK_EQUAL(0u, first->index_);
            CHECK_EQUAL(7u, first->value_.get().Value());
        }

        const auto again = sealed.FindOrAppend([](const Sealed &other) { return other.Value() == 7u; }, 8u);

        CHECK_TRUE(Present(again));

        if (again)
        {
            CHECK_EQUAL(0u, again->index_);
            CHECK_EQUAL(7u, again->value_.get().Value());
        }

        CHECK_EQUAL(1u, sealed.Size());

        const auto second = sealed.Append(8u);

        CHECK_TRUE(Present(second));

        if (second)
        {
            CHECK_EQUAL(1u, second->index_);
            CHECK_EQUAL(8u, second->value_.get().Value());
        }

        uint32_t seen = 0;

        sealed.ForEach([&seen](uint32_t at, Sealed &value)
                       {
                           CHECK_EQUAL(at + 7, value.Value());
                           seen++;

                           return true;
                       });

        CHECK_EQUAL(2u, seen);
    }

    TEST(AppendOnlyListTests, TasksAddingTogetherAgreeOnTheIndexOfEveryElement)
    {
        AppendOnlyList<Number> numbers;

        NumberThread tasks[NUMBER_THREADS];

        for (uint32_t task_index = 0; task_index < NUMBER_THREADS; task_index++)
        {
            tasks[task_index].list_ = &numbers;
            tasks[task_index].step_ = NUMBER_STEPS[task_index];
            tasks[task_index].unfound_ = 0;

            for (uint32_t number = 0; number < NUMBER_COUNT; number++)
            {
                tasks[task_index].index_of_[number] = NUMBER_NONE;
            }
        }

        pthread_t threads[NUMBER_THREADS];

        for (uint32_t task_index = 0; task_index < NUMBER_THREADS; task_index++)
        {
            pthread_create(&threads[task_index], nullptr, number_task_worker, &tasks[task_index]);
        }

        for (uint32_t task_index = 0; task_index < NUMBER_THREADS; task_index++)
        {
            pthread_join(threads[task_index], nullptr);
        }

        uint32_t unfound = 0;
        uint32_t out_of_range = 0;
        uint32_t not_the_same = 0;

        for (uint32_t task_index = 0; task_index < NUMBER_THREADS; task_index++)
        {
            unfound += tasks[task_index].unfound_;

            for (uint32_t number = 0; number < NUMBER_COUNT; number++)
            {
                if (tasks[task_index].index_of_[number] != tasks[0].index_of_[number])
                {
                    not_the_same++;
                }

                if (tasks[0].index_of_[number] >= NUMBER_COUNT)
                {
                    out_of_range++;
                }
            }
        }

        CHECK_EQUAL(0u, unfound);            //  each of them was added, or found already there
        CHECK_EQUAL(0u, out_of_range);       //  every index is one of the numbers there are
        CHECK_EQUAL(0u, not_the_same);       //  one index for one number, whatever task asked first

        //  No two of them share an index, so all of them are used and each number is once in the list.

        bool used[NUMBER_COUNT] = {};
        uint32_t repeated = 0;

        for (uint32_t number = 0; number < NUMBER_COUNT; number++)
        {
            const uint32_t index = tasks[0].index_of_[number];

            if (index < NUMBER_COUNT)
            {
                repeated += used[index] ? 1 : 0;
                used[index] = true;
            }
        }

        CHECK_EQUAL(0u, repeated);
        CHECK_EQUAL(NUMBER_COUNT, numbers.Size());

        uint32_t misplaced = 0;
        uint32_t seen = 0;

        numbers.ForEach([&misplaced, &seen, &tasks](uint32_t at, Number &value)
                        {
                            if ((value.number_ >= NUMBER_COUNT) || (tasks[0].index_of_[value.number_] != at))
                            {
                                misplaced++;
                            }

                            seen++;

                            return true;
                        });

        CHECK_EQUAL(NUMBER_COUNT, seen);        //  each number once, and where the tasks were told it was
        CHECK_EQUAL(0u, misplaced);
    }
}
