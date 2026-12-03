#pragma once

#include "test.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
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

        // A snapshot taken apart, so a test can write it as another build would (see the layout above
        // Engine::Serialize)
        struct Parsed
        {
            struct Type
            {
                uint64_t size;
                std::string name;
            };
            struct StoredArchetype
            {
                std::vector<uint64_t> types; // In the order of their bytes in an entity
                uint64_t chunks, active, count;
                std::vector<Byte> entities;
            };

            uint32_t magic, version;
            std::vector<Type> types;
            std::vector<Byte> slots; // The id counter through the free list, kept as it is
            std::vector<StoredArchetype> archetypes;

            size_t EntitySize(const StoredArchetype& a) const
            {
                size_t size = sizeof(Entity);
                for (const auto t : a.types)
                    size += types[t].size;
                return size;
            }

            uint64_t TypeId(std::string_view name) const
            {
                for (uint64_t t = 0; t < types.size(); t++)
                    if (types[t].name == name)
                        return t;
                return ~0ull;
            }
        };

        inline Parsed Parse(const std::vector<Byte>& data)
        {
            size_t pos = 0;
            auto read  = [&]<typename T>(T& value)
            {
                std::memcpy(&value, data.data() + pos, sizeof(T));
                pos += sizeof(T);
            };
            auto u64 = [&]()
            {
                uint64_t v;
                read(v);
                return v;
            };

            Parsed p;
            read(p.magic);
            read(p.version);
            p.types.resize(u64());
            for (auto& t : p.types)
            {
                t.size     = u64();
                const auto len = u64();
                t.name.assign(reinterpret_cast<const char*>(data.data() + pos), len);
                pos += len;
            }

            const size_t slotsStart = pos;
            u64(); // Id counter
            u64(); // Next location
            pos += u64() * sizeof(uint64_t); // Slots
            pos += u64() * sizeof(uint64_t); // Free list
            p.slots.assign(data.begin() + slotsStart, data.begin() + pos);

            p.archetypes.resize(u64());
            for (auto& a : p.archetypes)
            {
                a.types.resize(u64());
                for (auto& t : a.types)
                    t = u64();
                a.chunks = u64();
                a.active = u64();
                a.count  = u64();
                const size_t bytes = a.count * p.EntitySize(a);
                a.entities.assign(data.begin() + pos, data.begin() + pos + bytes);
                pos += bytes;
            }
            return p;
        }

        inline std::vector<Byte> Write(const Parsed& p)
        {
            std::vector<Byte> data;
            auto write = [&]<typename T>(const T& value)
            {
                const auto* bytes = reinterpret_cast<const Byte*>(&value);
                data.insert(data.end(), bytes, bytes + sizeof(T));
            };

            write(p.magic);
            write(p.version);
            write((uint64_t)p.types.size());
            for (const auto& t : p.types)
            {
                write(t.size);
                write((uint64_t)t.name.size());
                data.insert(data.end(), reinterpret_cast<const Byte*>(t.name.data()), reinterpret_cast<const Byte*>(t.name.data()) + t.name.size());
            }
            data.insert(data.end(), p.slots.begin(), p.slots.end());
            write((uint64_t)p.archetypes.size());
            for (const auto& a : p.archetypes)
            {
                write((uint64_t)a.types.size());
                for (const auto t : a.types)
                    write(t);
                write(a.chunks);
                write(a.active);
                write(a.count);
                data.insert(data.end(), a.entities.begin(), a.entities.end());
            }
            return data;
        }

        // The snapshot as a build would write it that gives type t the id newId[t]: the type table, each archetype's
        // type list (ascending) and every entity's component bytes are reordered to match. Ids newId leaves out are
        // empty entries in the table, for the test to fill.
        inline Parsed Renumber(const Parsed& p, const std::vector<uint64_t>& newId)
        {
            Parsed out = p;
            out.types.assign(*std::ranges::max_element(newId) + 1, Parsed::Type {});
            for (uint64_t t = 0; t < p.types.size(); t++)
                out.types[newId[t]] = p.types[t];

            for (size_t i = 0; i < p.archetypes.size(); i++)
            {
                const auto& from = p.archetypes[i];
                auto& to         = out.archetypes[i];

                // Where each component is in an entity before
                std::vector<size_t> offsets;
                size_t offset = sizeof(Entity);
                for (const auto t : from.types)
                {
                    offsets.push_back(offset);
                    offset += p.types[t].size;
                }

                std::vector<size_t> order(from.types.size());
                for (size_t k = 0; k < order.size(); k++)
                    order[k] = k;
                std::ranges::sort(order, [&](size_t a, size_t b) { return newId[from.types[a]] < newId[from.types[b]]; });

                to.types.clear();
                for (const auto k : order)
                    to.types.push_back(newId[from.types[k]]);

                const size_t size = p.EntitySize(from);
                to.entities.clear();
                for (uint64_t e = 0; e < from.count; e++)
                {
                    const Byte* entity = from.entities.data() + e * size;
                    to.entities.insert(to.entities.end(), entity, entity + sizeof(Entity));
                    for (const auto k : order)
                        to.entities.insert(to.entities.end(), entity + offsets[k], entity + offsets[k] + p.types[from.types[k]].size);
                }
            }
            return out;
        }

        // Every id in reverse, after one id for a type this build doesn't have: as if a component had been removed, and
        // every file had linked in the opposite order
        inline Parsed OtherBuild(const Parsed& p)
        {
            std::vector<uint64_t> newId(p.types.size());
            for (uint64_t t = 0; t < p.types.size(); t++)
                newId[t] = p.types.size() - t;
            auto other     = Renumber(p, newId);
            other.types[0] = Parsed::Type {.size = 12, .name = "RemovedComponent"};
            return other;
        }

        // Loads into a new engine: 1 if it loads, 0 if it is refused and the engine is left empty, -1 if it is refused
        // and something is left behind
        inline int Loads(const Parsed& p)
        {
            Engine engine;
            if (engine.Deserialize(Write(p)))
                return 1;
            return engine.EntityCount() == 0 && engine.ArchetypeCount() == 0 ? 0 : -1;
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

    // A snapshot from a build that numbers the component types differently loads by name, into the same state
    TEST(Snapshot, OtherTypeNumbering)
    {
        Engine original;
        const auto handles = SnapshotTest::BuildEngine(original);
        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));

        const auto parsed = SnapshotTest::Parse(data);
        ASSERT_TRUE(SnapshotTest::Write(parsed) == data); // The test reads the format right
        const auto other = SnapshotTest::Write(SnapshotTest::OtherBuild(parsed));
        EXPECT_FALSE(other == data);

        Engine restored;
        ASSERT_TRUE(restored.Deserialize(other));
        EXPECT_TRUE(SnapshotTest::SameEntities(original, restored));
        for (const auto& h : handles)
        {
            EXPECT_EQ(original.IsAlive(h), restored.IsAlive(h));
        }

        // Written again, it is this build's snapshot
        std::vector<Byte> again;
        ASSERT_TRUE(restored.Serialize(again));
        EXPECT_TRUE(data == again);

        // And it carries on the same way
        for (int i = 0; i < 30; i++)
        {
            auto a = original.CreateEntityFromComponents(Velocity(i, 1), IntComp(i), Position(i, 2));
            auto b = restored.CreateEntityFromComponents(Velocity(i, 1), IntComp(i), Position(i, 2));
            EXPECT_EQ(a.id, b.id);
            original.AddComponent(a, Comp3 {});
            restored.AddComponent(b, Comp3 {});
        }
        EXPECT_TRUE(SnapshotTest::SameEntities(original, restored));
    }

    // Matching by name: a type the entities use must exist here, under a name no other type has, with the same size;
    // the types they don't use don't matter
    TEST(Snapshot, TypeMatching)
    {
        Engine original;
        SnapshotTest::BuildEngine(original);
        std::vector<Byte> data;
        ASSERT_TRUE(original.Serialize(data));
        const auto other = SnapshotTest::OtherBuild(SnapshotTest::Parse(data));
        EXPECT_EQ(SnapshotTest::Loads(other), 1);

        // A type the entities use, renamed (or missing here)
        auto renamed = other;
        renamed.types[renamed.TypeId("Position")].name = "Location";
        EXPECT_EQ(SnapshotTest::Loads(renamed), 0);

        // With another size
        auto resized = other;
        resized.types[resized.TypeId("Velocity")].size += 4;
        EXPECT_EQ(SnapshotTest::Loads(resized), 0);

        // A name two of the snapshot's types share
        auto shared = other;
        shared.types[shared.TypeId("Comp4")].name = "Position";
        EXPECT_EQ(SnapshotTest::Loads(shared), 0);

        // No Entity type to read the handles with
        auto noEntity = other;
        noEntity.types[noEntity.TypeId("Entity")].name = "Handle";
        EXPECT_EQ(SnapshotTest::Loads(noEntity), 0);

        // Types no archetype uses may be missing or different
        auto unused = other;
        unused.types[unused.TypeId("Comp4")].name = "Comp4Before";
        unused.types[unused.TypeId("Comp5")].size = 99;
        EXPECT_EQ(SnapshotTest::Loads(unused), 1);

        // The same build's table with a change in an unused type: matched by name too
        auto sameBuild = SnapshotTest::Parse(data);
        sameBuild.types[sameBuild.TypeId("Comp5")].name = "Comp5Before";
        EXPECT_EQ(SnapshotTest::Loads(sameBuild), 1);
    }
} // namespace EVA::ECS
