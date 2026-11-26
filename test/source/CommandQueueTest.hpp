#pragma once

#include "test.hpp"

namespace EVA::ECS
{
    TEST(CommandQueue, CreateEntity)
    {
        Engine engine;
        CommandQueue cq(engine);

        auto cl1 = ComponentList::Create<Position, Velocity>();
        auto cl2 = ComponentList::Create<Position, Velocity, IntComp>();

        for (size_t i = 0; i < 5; i++)
        {
            cq.CreateEntity(cl1);
        }

        for (size_t i = 0; i < 5; i++)
        {
            cq.CreateEntity(cl2);
        }

        EXPECT_EQ(engine.EntityCount(), 10);
        EXPECT_EQ(engine.ArchetypeCount(), 0);

        cq.Execute();

        EXPECT_EQ(engine.EntityCount(), 10);
        EXPECT_EQ(engine.ArchetypeCount(), 2);

        EXPECT_EQ(engine.GetArchetype(0).GetComponents(), cl1);
        EXPECT_EQ(engine.GetArchetype(1).GetComponents(), cl2);
    }

    TEST(CommandQueue, CreateEntityFromComponents)
    {
        Engine engine;
        CommandQueue cq(engine);

        auto cl1 = ComponentList::Create<Position, Velocity>();
        auto cl2 = ComponentList::Create<Position, IntComp>();

        for (int i = 0; i < 5; i++)
        {
            Position p(i * 2, i * 3);
            Velocity v(i * 4, i * 5);
            cq.CreateEntityFromComponents(p, v);
        }

        for (int i = 5; i < 10; i++)
        {
            Position p(i * 6, i * 7);
            IntComp c(i * 8);
            cq.CreateEntityFromComponents(p, c);
        }

        EXPECT_EQ(engine.EntityCount(), 10);
        EXPECT_EQ(engine.ArchetypeCount(), 0);

        cq.Execute();

        EXPECT_EQ(engine.EntityCount(), 10);
        EXPECT_EQ(engine.ArchetypeCount(), 2);

        EXPECT_EQ(engine.GetArchetype(0).GetComponents(), cl1);
        EXPECT_EQ(engine.GetArchetype(1).GetComponents(), cl2);

        {
            EntityIterator<Entity, Position, Velocity> it(engine.GetArchetypes(cl1, false));
            EXPECT_EQ(it.Count(), 5);
            EXPECT_EQ(it.ArchetypeCount(), 1);
            for (auto [e, p, v] : it)
            {
                EXPECT_EQ(p.x, e.index * 2);
                EXPECT_EQ(p.y, e.index * 3);
                EXPECT_EQ(v.x, e.index * 4);
                EXPECT_EQ(v.y, e.index * 5);
            }
        }
        {
            EntityIterator<Entity, Position, IntComp> it(engine.GetArchetypes(cl2, false));
            EXPECT_EQ(it.Count(), 5);
            EXPECT_EQ(it.ArchetypeCount(), 1);
            for (auto [e, p, i] : it)
            {
                EXPECT_EQ(p.x, e.index * 6);
                EXPECT_EQ(p.y, e.index * 7);
                EXPECT_EQ(i.value, e.index * 8);
            }
        }
    }

    TEST(CommandQueue, DestroyEntity)
    {
        Engine engine;
        CommandQueue cq(engine);

        auto cl = ComponentList::Create<Position, Velocity>();
        std::vector<Entity> entities;
        for (size_t i = 0; i < 10; i++)
        {
            entities.push_back(engine.CreateEntity(cl));
        }

        for (size_t i = 0; i < 5; i++)
        {
            cq.DestroyEntity(entities[i]);
        }

        EXPECT_EQ(engine.EntityCount(), 10);

        cq.Execute();

        EXPECT_EQ(engine.EntityCount(), 5);
    }

    TEST(CommandQueue, AddComponent)
    {
        Engine engine;
        CommandQueue cq(engine);

        auto cl_p  = ComponentList::Create<Position>();
        auto cl_pv = ComponentList::Create<Position, Velocity>();


        std::vector<Entity> entities;
        for (size_t i = 0; i < 10; i++)
        {
            entities.push_back(engine.CreateEntity(cl_p));
        }

        {
            EntityIterator<Entity, Position> it(engine.GetArchetypes(cl_p, false));
            EXPECT_EQ(it.Count(), 10);
            EXPECT_EQ(it.ArchetypeCount(), 1);
        }

        for (size_t i = 0; i < 5; i++)
        {
            cq.AddComponent<Velocity>(entities[i], Velocity(entities[i].id * 3, entities[i].id * 4));
        }

        {
            EntityIterator<Entity, Position> it(engine.GetArchetypes(cl_p, false));
            EXPECT_EQ(it.Count(), 10);
            EXPECT_EQ(it.ArchetypeCount(), 1);
        }

        cq.Execute();

        {
            EntityIterator<Entity, Position> it(engine.GetArchetypes(cl_p, false));
            EXPECT_EQ(it.Count(), 10);
            EXPECT_EQ(it.ArchetypeCount(), 2);
        }

        {
            EntityIterator<Entity, Position, Velocity> it(engine.GetArchetypes(cl_pv, false));
            EXPECT_EQ(it.Count(), 5);
            EXPECT_EQ(it.ArchetypeCount(), 1);
            for (auto [e, p, v] : it)
            {
                EXPECT_EQ(v.x, e.id * 3);
                EXPECT_EQ(v.y, e.id * 4);
            }
        }

        EXPECT_EQ(engine.EntityCount(), 10);
    }

    TEST(CommandQueue, BigQueue)
    {
        Engine engine;
        CommandQueue cq(engine);

        auto cl_pv = ComponentList::Create<Position, Velocity>();

        for (int i = 0; i < 10000; i++)
        {
            Position p(i, i * 2);
            Velocity v(i * 3, i * 4);
            cq.CreateEntityFromComponents(p, v);
        }
        EXPECT_EQ(engine.EntityCount(), 10000);
        EXPECT_EQ(engine.ArchetypeCount(), 0);

        cq.Execute();

        EXPECT_EQ(engine.EntityCount(), 10000);
        EXPECT_EQ(engine.ArchetypeCount(), 1);

        EXPECT_EQ(engine.GetArchetype(0).GetComponents(), cl_pv);

        {
            EntityIterator<Entity, Position, Velocity> it(engine.GetArchetypes(cl_pv, false));
            EXPECT_EQ(it.Count(), 10000);
            EXPECT_EQ(it.ArchetypeCount(), 1);
            for (auto [e, p, v] : it)
            {
                EXPECT_EQ(p.x, e.index);
                EXPECT_EQ(p.y, e.index * 2);
                EXPECT_EQ(v.x, e.index * 3);
                EXPECT_EQ(v.y, e.index * 4);
            }
        }
    }

    inline void Add1(ECS::Engine& engine, ECS::Entity entity)
    {
        Position& p = engine.GetComponent<Position>(entity);

        p.x = entity.id;
        p.y = entity.id * 2;
    }

    TEST(CommandQueue, AddFunctionCall)
    {
        Engine engine;
        CommandQueue cq(engine);

        auto cl_p = ComponentList::Create<Position>();

        std::vector<Entity> entities;
        for (size_t i = 0; i < 10; i++)
        {
            Position p = Position(0, 0);
            entities.push_back(engine.CreateEntityFromComponents(p));
        }

        for (size_t i = 0; i < 10; i++)
        {
            cq.AddFunctionCall(&Add1, entities[i]);
        }

        cq.Execute();

        {
            EntityIterator<Entity, Position> it(engine.GetArchetypes(cl_p, false));
            for (auto [e, p] : it)
            {
                EXPECT_EQ(p.x, e.id);
                EXPECT_EQ(p.y, e.id * 2);
            }
        }
    }

    inline void Sum2(ECS::Engine& engine, ECS::Entity entity1, ECS::Entity entity2)
    {
        Position& p1      = engine.GetComponent<Position>(entity1);
        const Position p2 = engine.GetComponent<Position>(entity2);

        p1.x += p2.x;
        p1.y += p2.y;
    }

    TEST(CommandQueue, AddFunctionCall2)
    {
        Engine engine;
        CommandQueue cq(engine);

        auto cl_p = ComponentList::Create<Position>();

        std::vector<Entity> entities;
        for (size_t i = 0; i < 10; i++)
        {
            Position p = Position(i, i * 2);
            entities.push_back(engine.CreateEntityFromComponents(p));
        }

        for (size_t i = 0; i < 5; i++)
        {
            cq.AddFunctionCall2(&Sum2, entities[i], entities[i + 5]);
        }

        cq.Execute();

        {
            EntityIterator<Entity, Position> it(engine.GetArchetypes(cl_p, false));
            for (int i = 0; i < 5; i++)
            {
                auto [e, p]   = it[i];
                auto [e2, p2] = it[i + 5];

                EXPECT_EQ(p.x, e.index + p2.x);
                EXPECT_EQ(p.y, e.index * 2 + p2.y);
            }
        }
    }
} // namespace EVA::ECS
