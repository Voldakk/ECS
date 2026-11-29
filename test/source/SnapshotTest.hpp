#pragma once

#include "test.hpp"

#include <cstring>
#include <iostream>
#include <vector>

namespace EVA::ECS
{
    namespace SnapshotTest
    {
        // Every entity of an engine in iteration order, archetype by archetype
        inline std::vector<Entity> AllEntities(Engine& engine)
        {
            std::vector<Entity> entities;
            for (Index a = 0; a < engine.ArchetypeCount(); a++)
            {
                auto& archetype = engine.GetArchetype(a);
                for (Index c = 0; c <= archetype.ActiveChunkIndex(); c++)
                {
                    auto& chunk = *archetype.m_Chunks[c];
                    for (Index i = 0; i < chunk.Count(); i++)
                    {
                        entities.push_back(chunk.GetEntity(i));
                    }
                }
            }
            return entities;
        }

        // Archetype order, chunk layout, entity order, handles and component bytes are all the same. Prints the first
        // difference. (The EXPECT macros only work inside a TEST.)
        inline bool SameEntities(Engine& a, Engine& b)
        {
            auto differ = [](const char* what, size_t x, size_t y)
            {
                std::cout << "  Snapshot: " << what << " differs: " << x << " vs " << y << std::endl;
                return false;
            };

            if (a.EntityCount() != b.EntityCount())
                return differ("entity count", a.EntityCount(), b.EntityCount());
            if (a.ArchetypeCount() != b.ArchetypeCount())
                return differ("archetype count", a.ArchetypeCount(), b.ArchetypeCount());

            for (Index i = 0; i < a.ArchetypeCount(); i++)
            {
                auto& aa = a.GetArchetype(i);
                auto& ba = b.GetArchetype(i);
                if (!(aa.GetComponents() == ba.GetComponents()))
                    return differ("archetype components at", i, i);
                if (aa.EntityCount() != ba.EntityCount())
                    return differ("archetype entity count", aa.EntityCount(), ba.EntityCount());
                if (aa.ChunkCount() != ba.ChunkCount())
                    return differ("chunk count", aa.ChunkCount(), ba.ChunkCount());
                if (aa.ActiveChunkIndex() != ba.ActiveChunkIndex())
                    return differ("active chunk", aa.ActiveChunkIndex(), ba.ActiveChunkIndex());

                const auto& info = aa.GetInfo();
                for (Index c = 0; c <= aa.ActiveChunkIndex(); c++)
                {
                    auto& ac = *aa.m_Chunks[c];
                    auto& bc = *ba.m_Chunks[c];
                    if (ac.Count() != bc.Count())
                        return differ("chunk entity count", ac.Count(), bc.Count());
                    for (Index e = 0; e < ac.Count(); e++)
                    {
                        if (ac.GetEntity(e).id != bc.GetEntity(e).id || ac.GetEntity(e).index != bc.GetEntity(e).index)
                            return differ("entity id", ac.GetEntity(e).id, bc.GetEntity(e).id);
                        for (Index k = 0; k < info.componentInfo.size(); k++)
                        {
                            if (std::memcmp(ac.GetComponent(k, e), bc.GetComponent(k, e), info.componentInfo[k].size) != 0)
                                return differ("component bytes of entity", ac.GetEntity(e).id, k);
                        }
                    }
                }
            }
            return true;
        }

        // An engine that has been through creates, deletes and archetype moves, so its ids, slots and free list are
        // not trivial. Returns every handle it ever made, dead ones included.
        inline std::vector<Entity> BuildEngine(Engine& engine)
        {
            std::vector<Entity> handles;
            for (int i = 0; i < 40; i++)
            {
                handles.push_back(engine.CreateEntityFromComponents(Position(i, -i)));
                handles.push_back(engine.CreateEntityFromComponents(Position(i, i * 2), Velocity(i * 3, 7)));
                if (i % 3 == 0)
                {
                    handles.push_back(engine.CreateEntityFromComponents(StructComponentA(i, i + 1, i + 2, (short)i, i % 2 == 0, true), IntComp(i)));
                }
            }

            // Deleted in a scattered order, so the free list order matters
            for (size_t i = 0; i < handles.size(); i += 7)
            {
                engine.DeleteEntity(handles[i]);
            }
            for (size_t i = handles.size() - 1; i > handles.size() - 10; i -= 2)
            {
                engine.DeleteEntity(handles[i]);
            }

            // Archetype moves
            for (size_t i = 1; i < handles.size(); i += 5)
            {
                engine.AddComponent(handles[i], IntComp((int)i * 100));
            }
            for (size_t i = 3; i < handles.size(); i += 11)
            {
                engine.RemoveComponent<Velocity>(handles[i]);
            }

            // An archetype that is empty again
            auto lonely = engine.CreateEntityFromComponents(Comp1 {});
            handles.push_back(lonely);
            engine.DeleteEntity(lonely);

            return handles;
        }
    } // namespace SnapshotTest

    TEST(Snapshot, RoundTrip)
    {
        Engine original;
        const auto handles = SnapshotTest::BuildEngine(original);

        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));

        Engine restored;
        ASSERT_TRUE(restored.Deserialize(data));

        EXPECT_TRUE(SnapshotTest::SameEntities(original, restored));

        // Every handle means the same in both, the dead ones included
        for (const auto& h : handles)
        {
            EXPECT_EQ(original.IsAlive(h), restored.IsAlive(h));
            const auto a = original.TryGetComponent<Position>(h);
            const auto b = restored.TryGetComponent<Position>(h);
            EXPECT_EQ(a.has_value(), b.has_value());
            if (a && b)
            {
                EXPECT_TRUE(*a == *b);
            }
        }

        // The same snapshot again
        std::vector<Byte> again;
        ASSERT_TRUE(restored.Serialize(again));
        EXPECT_TRUE(data == again);
    }

    // Loading over a used engine: ClearEntities, then Deserialize, gives the same state as loading into a new engine
    TEST(Snapshot, ClearThenLoad)
    {
        Engine original;
        SnapshotTest::BuildEngine(original);

        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));

        Engine reused;
        SnapshotTest::BuildEngine(reused);
        reused.CreateEntityFromComponents(Position(9, 9));
        EXPECT_FALSE(reused.Deserialize(data)); // Not empty
        reused.ClearEntities();
        EXPECT_EQ(reused.EntityCount(), 0);
        EXPECT_EQ(reused.ArchetypeCount(), 0);
        ASSERT_TRUE(reused.Deserialize(data));

        EXPECT_TRUE(SnapshotTest::SameEntities(original, reused));
        std::vector<Byte> again;
        ASSERT_TRUE(reused.Serialize(again));
        EXPECT_TRUE(data == again);
    }

    TEST(Snapshot, SameHandlesAfterwards)
    {
        Engine original;
        SnapshotTest::BuildEngine(original);

        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));
        Engine restored;
        ASSERT_TRUE(restored.Deserialize(data));

        // The id counter and the free list (in order) hand out the same ids and slots, and new archetypes line up
        for (int i = 0; i < 50; i++)
        {
            const auto a = i % 2 == 0 ? original.CreateEntityFromComponents(Position(i, i)) : original.CreateEntityFromComponents(Comp2 {}, IntComp(i));
            const auto b = i % 2 == 0 ? restored.CreateEntityFromComponents(Position(i, i)) : restored.CreateEntityFromComponents(Comp2 {}, IntComp(i));
            EXPECT_EQ(a.id, b.id);
            EXPECT_EQ(a.index, b.index);
        }

        // Placeholders draw from the same allocator
        const auto pa = original.CreateEntityPlaceholder();
        const auto pb = restored.CreateEntityPlaceholder();
        EXPECT_EQ(pa.id, pb.id);
        EXPECT_EQ(pa.index, pb.index);
        original.CreateEntityFromPlaceholder(pa, ComponentList::Create<Position>());
        restored.CreateEntityFromPlaceholder(pb, ComponentList::Create<Position>());

        EXPECT_TRUE(SnapshotTest::SameEntities(original, restored));
    }

    TEST(Snapshot, ChunkLayout)
    {
        Engine original;
        std::vector<Entity> handles;
        for (int i = 0; i < 20000; i++)
        {
            handles.push_back(original.CreateEntityFromComponents(Position(i, i)));
        }
        // Several chunks, with empty ones left at the end
        for (int i = 0; i < 13000; i++)
        {
            original.DeleteEntity(handles[(i * 7919) % handles.size()]);
        }

        auto& archetype = original.GetArchetype(0);
        EXPECT_GT(archetype.ChunkCount(), 1);
        EXPECT_GT(archetype.ChunkCount(), archetype.ActiveChunkIndex() + 1);

        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));
        Engine restored;
        ASSERT_TRUE(restored.Deserialize(data));
        EXPECT_TRUE(SnapshotTest::SameEntities(original, restored));

        // Growing again fills the same chunks in the same places
        for (int i = 0; i < 9000; i++)
        {
            original.CreateEntityFromComponents(Position(-i, i));
            restored.CreateEntityFromComponents(Position(-i, i));
        }
        EXPECT_TRUE(SnapshotTest::SameEntities(original, restored));
    }

    TEST(Snapshot, Exclude)
    {
        Engine original;
        auto keep1 = original.CreateEntityFromComponents(Position(1, 1));
        auto local = original.CreateEntityFromComponents(Position(2, 2), Comp0 {});
        auto keep2 = original.CreateEntityFromComponents(Position(3, 3), Velocity(1, 1));

        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data, ComponentList::Create<Comp0>()));

        Engine restored;
        ASSERT_TRUE(restored.Deserialize(data));

        EXPECT_EQ(restored.EntityCount(), 2);
        EXPECT_TRUE(restored.IsAlive(keep1));
        EXPECT_TRUE(restored.IsAlive(keep2));
        EXPECT_FALSE(restored.IsAlive(local));

        // The left-out entity's archetype is still there, empty, so the order is unchanged
        ASSERT_EQ(restored.ArchetypeCount(), original.ArchetypeCount());
        EXPECT_TRUE(restored.GetArchetype(1).GetComponents() == original.GetArchetype(1).GetComponents());
        EXPECT_EQ(restored.GetArchetype(1).EntityCount(), 0);

        // Its slot is free, as if it had been deleted: the next entity gets it, with a new id
        original.DeleteEntity(local);
        const auto a = original.CreateEntityFromComponents(IntComp(5));
        const auto b = restored.CreateEntityFromComponents(IntComp(5));
        EXPECT_EQ(b.index, local.index);
        EXPECT_EQ(a.index, b.index);
        EXPECT_EQ(a.id, b.id);
    }

    TEST(Snapshot, NotifiesSystems)
    {
        static std::vector<EntityId> s_Created;
        class CountingSystem : public System
        {
          public:
            void OnEntityCreated(Entity e) override
            {
                s_Created.push_back(e.id);
                // Callbacks may change the restored components (e.g. a handle into the system's own table)
                if (auto c = GetEngine().TryGetComponent<IntComp>(e))
                {
                    c->value = -1;
                }
            }
        };

        Engine original;
        SnapshotTest::BuildEngine(original);
        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));

        {
            Engine restored;
            restored.AddSystem<CountingSystem>();
            s_Created.clear();
            ASSERT_TRUE(restored.Deserialize(data, false));
            EXPECT_EQ(s_Created.size(), 0);
        }

        Engine restored;
        restored.AddSystem<CountingSystem>();
        s_Created.clear();
        ASSERT_TRUE(restored.Deserialize(data));

        // Once per entity, in iteration order
        const auto entities = SnapshotTest::AllEntities(original);
        ASSERT_EQ(s_Created.size(), entities.size());
        for (size_t i = 0; i < entities.size(); i++)
        {
            EXPECT_EQ(s_Created[i], entities[i].id);
        }
        for (auto [e, c] : restored.GetEntityIterator<IntComp>())
        {
            EXPECT_EQ(c.value, -1);
        }
    }

    TEST(Snapshot, Refusals)
    {
        Engine original;
        SnapshotTest::BuildEngine(original);
        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));

        // Only into an empty engine
        {
            Engine busy;
            busy.CreateEntityFromComponents(Position(0, 0));
            EXPECT_FALSE(busy.Deserialize(data));
            EXPECT_EQ(busy.EntityCount(), 1);
        }

        // Every truncation fails and leaves the engine empty, so the full snapshot still loads afterwards
        Engine restored;
        for (size_t size = 0; size < data.size(); size += 1 + size / 64)
        {
            EXPECT_FALSE(restored.Deserialize(std::span<const Byte>(data.data(), size)));
            EXPECT_EQ(restored.EntityCount(), 0);
            EXPECT_EQ(restored.ArchetypeCount(), 0);
        }

        // Trailing bytes and a wrong magic number
        auto longer = data;
        longer.push_back(0);
        EXPECT_FALSE(restored.Deserialize(longer));
        auto wrong = data;
        wrong[0] ^= 0xFF;
        EXPECT_FALSE(restored.Deserialize(wrong));

        ASSERT_TRUE(restored.Deserialize(data));
        EXPECT_TRUE(SnapshotTest::SameEntities(original, restored));

        // Not while a placeholder waits for its command queue
        Engine pending;
        pending.CreateEntityFromComponents(Position(0, 0));
        const auto placeholder = pending.CreateEntityPlaceholder();
        std::vector<Byte> refused;
        EXPECT_FALSE(pending.Serialize(refused));
        EXPECT_TRUE(refused.empty());
        pending.CreateEntityFromPlaceholder(placeholder, ComponentList::Create<Position>());
        EXPECT_TRUE(pending.Serialize(refused));
    }
} // namespace EVA::ECS
