#pragma once

#include "test.hpp"

namespace EVA::ECS
{
    TEST(Process, SplitKeepsAMinimumPerRange)
    {
        Engine engine;
        for (int i = 0; i < 100; i++)
        {
            engine.CreateEntityFromComponents(IntComp(i));
        }

        auto it = engine.GetEntityIterator<IntComp>();

        // 100 entities with at least 32 each: 3 ranges (33, 33, 34), not 16
        auto ranges = it.Split(16);
        EXPECT_EQ(ranges.size(), 3);

        size_t expected = 0;
        for (auto& [b, e] : ranges)
        {
            EXPECT_EQ(b.Pos(), expected);
            expected = e.Pos();
        }
        EXPECT_EQ(expected, 100);
        for (auto& [b, e] : ranges)
        {
            EXPECT_GE(e.Pos() - b.Pos(), 32);
        }

        // Fewer than the minimum: one range
        EXPECT_EQ(it.Split(16, 200).size(), 1);
        // No minimum: as many as asked for
        EXPECT_EQ(it.Split(10, 1).size(), 10);

    }

    TEST(Process, SplitNoRangeBelowMinimum)
    {
        Engine engine;
        for (int i = 0; i < 97; i++)
        {
            engine.CreateEntityFromComponents(IntComp(i));
        }

        // 97 = 3 * 32 + 1: three ranges of 32 or 33
        auto ranges = engine.GetEntityIterator<IntComp>().Split(16);
        EXPECT_EQ(ranges.size(), 3);
        for (auto& [b, e] : ranges)
        {
            EXPECT_GE(e.Pos() - b.Pos(), 32);
        }
    }

    TEST(Process, SplitEmpty)
    {
        Engine engine;
        auto it = engine.GetEntityIterator<IntComp>();
        EXPECT_EQ(it.Split(16).size(), 0);
    }

    TEST(Process, MinimumPerRange)
    {
        Engine engine;
        for (int i = 0; i < 100; i++)
        {
            engine.CreateEntityFromComponents(IntComp(i));
        }

        // Every entity once, in ranges of at least `min` entities: `min` 1 gives as many ranges as asked for, 60 only one
        for (const size_t min : {(size_t)1, (size_t)25, (size_t)60})
        {
            std::vector<int> seen(100, 0);
            engine.GetEntityIterator<IntComp>().Process(10, min,
            [&](auto&& data)
            {
                auto [e, c] = data;
                seen[(size_t)c.value]++;
            });
            EXPECT_EQ(std::count(seen.begin(), seen.end(), 1), 100);

            std::vector<int> range_of(100, -1);
            engine.GetEntityIterator<IntComp>().ProcessWithCQ(10, min, engine,
            [&](size_t thread, CommandQueue&, auto&& data)
            {
                auto [e, c] = data;
                range_of[(size_t)c.value] = (int)thread;
            });
            EXPECT_TRUE(std::is_sorted(range_of.begin(), range_of.end()));
            EXPECT_EQ(range_of.front(), 0);
            EXPECT_EQ(range_of.back(), min == 1 ? 9 : min == 25 ? 3 : 0);
        }
    }

    TEST(Process, ProcessWithCQReusesQueues)
    {
        Engine engine;
        for (int i = 0; i < 200; i++)
        {
            engine.CreateEntityFromComponents(IntComp(i));
        }

        // Two calls: the second gets the first one's (executed and cleared) queues from the pool
        for (int pass = 0; pass < 2; pass++)
        {
            engine.GetEntityIterator<IntComp>().ProcessWithCQ(8, engine,
            [](size_t thread, CommandQueue& cq, auto&& data)
            {
                auto [e, c] = data;
                if (c.value % 2 == 0)
                {
                    cq.CreateEntityFromComponents(Position(c.value, (int)thread));
                }
            });
        }

        EXPECT_EQ(engine.GetEntityIterator<Position>().Count(), 200);
        EXPECT_EQ(engine.EntityCount(), 400);
    }

    TEST(Process, PooledQueuesNest)
    {
        Engine engine;
        engine.CreateEntityFromComponents(IntComp(1));

        PooledCommandQueue outer(engine);
        outer.Get().CreateEntityFromComponents(IntComp(2));
        {
            PooledCommandQueue inner(engine);
            EXPECT_NE(&inner.Get(), &outer.Get());
            inner.Get().CreateEntityFromComponents(IntComp(3));
            inner.Get().Execute();
        }
        outer.Get().Execute();

        EXPECT_EQ(engine.GetEntityIterator<IntComp>().Count(), 3);
    }
} // namespace EVA::ECS
