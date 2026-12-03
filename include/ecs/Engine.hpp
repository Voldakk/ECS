#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "Archetype.hpp"
#include "CommandQueue.hpp"
#include "Component.hpp"
#include "Core.hpp"
#include "System.hpp"

namespace EVA::ECS
{
    class System;
    class Engine
    {
      public:
        using ArchetypeMap = std::unordered_map<ComponentList, Index>;

        Engine();

        Entity CreateEntity();
        Entity CreateEntity(const ComponentList& components);
        Entity CreateEntity(const ComponentList& components, const Byte* data);

        Entity CreateEntityPlaceholder();
        void CreateEntityFromPlaceholder(Entity entity, const ComponentList& components);
        void CreateEntityFromPlaceholder(Entity entity, const ComponentList& components, const Byte* data);

        template <typename... T> Entity CreateEntityFromComponents(const T&... components);

        // Does nothing if the entity is not alive
        void DeleteEntity(const Entity& entity);

        // True if the entity has been created and not deleted. Location slots are reused, so a deleted handle must not
        // be used to read components: its slot may belong to a newer entity. A placeholder from CreateEntityPlaceholder
        // is not alive until its command queue has created it.
        bool IsAlive(const Entity& entity) const;

        std::optional<Index> GetArchetypeIndex(const ComponentList& components) const;
        Archetype& GetArchetype(Index index);

        template <typename... T> std::vector<Archetype*> GetArchetypes(bool allowEmpty = false);

        std::vector<Archetype*> GetArchetypes(const ComponentList& components, bool allowEmpty = false);
        std::vector<Archetype*> GetArchetypes(const ComponentFilter& filter, bool allowEmpty = false);

        template <typename... T> inline EntityIterator<Entity, T...> GetEntityIterator();

        Index EntityCount() const { return m_EntityCount; }
        Index ArchetypeCount() { return m_Archetypes.size(); }

        // Adding a component the entity already has overwrites it; removing one it doesn't have, or adding/removing on an
        // entity that is not alive, does nothing
        template <typename T> void AddComponent(Entity& entity);
        void AddComponent(Entity& entity, const ComponentType type);

        template <typename T> void AddComponent(Entity& entity, const T& component);
        void AddComponent(Entity& entity, const ComponentType type, const Byte* data);

        template <typename T> void RemoveComponent(Entity& entity);
        void RemoveComponent(Entity& entity, const ComponentType type);

        // The entity must be alive
        template <typename T> T& GetComponent(const Entity& entity);
        // Empty if the entity is not alive or doesn't have the component
        template <typename T> OptionalRef<T> TryGetComponent(const Entity& entity);
        Byte* GetComponent(const Entity& entity, const ComponentType type);

        template <typename T> T* AddSystem();

        void UpdateSystems();

        // Snapshots
        //
        // Serialize writes the complete state of the entities: every archetype in creation order (empty ones included)
        // with its chunk count, every entity in iteration order with its id, index and component bytes, the id counter,
        // every location slot (live or free) and the free slot list in order. Deserialize rebuilds exactly that state in
        // an empty engine, so the restored engine iterates in the same order, gives every handle the same meaning, and
        // hands out the same ids and indices to entities created afterwards. Systems are not part of it.
        //
        // Components are copied as bytes, so they must be plain data without pointers (entity handles are fine).
        //
        // Component type ids follow registration order, which is static initialization order: the first source file
        // (in link order) to use a component registers it. So two builds of the same components can number them
        // differently. The snapshot lists its types, and Deserialize matches them to this build's by name, so it loads
        // into any build that has every component its entities use, with the same name and size. The archetypes keep
        // their creation order; each one's component layout follows this build's numbering. Types are matched by the
        // name given to EVA_ECS_REGISTER_COMPONENT: a name two types share (in either build) can't be matched, except
        // between builds with identical type tables.
        //
        // Entities in archetypes containing any of `exclude` are left out, as if they had been deleted just before the
        // snapshot: their slots are written free (pushed onto the free list in iteration order) and their archetypes are
        // kept, empty, so the archetype order is unchanged. Use it for state that only one process has.
        //
        // Serialize fails (returns false, writes nothing) while placeholders from a command queue are waiting to be
        // created, since they have ids and slots but no data yet.
        bool Serialize(std::vector<Byte>& out, const ComponentList& exclude = {}) const;

        // Fails (returns false) if the engine isn't empty, leaving it as it was, or if the data is malformed or uses a
        // component this build doesn't have (by name and size), leaving it empty. With `notifySystems`, every system gets OnEntityCreated for every restored entity, in iteration
        // order, after all of them exist (so a callback can look up other entities), e.g. to allocate a per-entity
        // resource. The callbacks may change the restored components, such as a handle into a system's own table.
        bool Deserialize(std::span<const Byte> data, bool notifySystems = true);

        // Removes every entity and archetype: back to a new engine's state, with the systems kept. Systems are not
        // notified (no OnEntityDestroyed), so a system that keeps per-entity resources must drop them itself. Used to
        // load a snapshot into an engine whose systems are already set up.
        void ClearEntities();

        // Command queues for ProcessWithCQ, kept between calls so their buffers aren't allocated again. AcquireQueues
        // hands out `count` queues after the ones already in use (a nested ProcessWithCQ, e.g. from a command, gets its own);
        // ReleaseQueues gives them back, last acquired first. Not thread-safe: call from the thread that runs the loop.
        std::span<std::unique_ptr<CommandQueue>> AcquireQueues(size_t count);
        void ReleaseQueues(size_t count);

      private:
        Index m_EntityIdCounter;
        Index m_EntityCount;

        // CommandQueues create placeholders from worker threads (ProcessWithCQ), so allocating ids and location indices
        // is locked. New indices are handed out from m_NextLocationIndex; m_EntityLocations only grows when the entity
        // is actually created (on the executing thread), so readers on other threads never see it reallocate.
        std::unique_ptr<std::mutex> m_AllocationMutex = std::make_unique<std::mutex>(); // unique_ptr keeps Engine movable
        Index m_NextLocationIndex = 0;

        Index AllocateLocationIndex();
        void SetLocation(Index index, const EntityLocation& location);

        std::vector<EntityLocation> m_EntityLocations;
        // Used as a stack: the last freed slot is reused first. A vector, so snapshots can read it in order.
        std::vector<Index> m_FreeEntetyLocationIndices;

        ArchetypeMap m_ArchetypeMap;
        std::vector<Archetype> m_Archetypes;

        std::vector<std::shared_ptr<System>> m_Systems;

        std::vector<std::unique_ptr<CommandQueue>> m_QueuePool;
        size_t m_QueuesInUse = 0;

        Entity GetNextEntity();

        Archetype& CreateArchetype(const ComponentList& components);
        std::pair<Index, Archetype&> GetOrCreateArchetype(const ComponentList& components);
    };

    // A command queue from the engine's pool for the current scope, instead of constructing one (which allocates its
    // buffer). Commands not executed when it goes out of scope are dropped, as with a queue of its own.
    class PooledCommandQueue
    {
      public:
        explicit PooledCommandQueue(Engine& engine) : m_Engine(engine), m_Queue(*engine.AcquireQueues(1)[0]) {}
        ~PooledCommandQueue() { m_Engine.ReleaseQueues(1); }

        PooledCommandQueue(const PooledCommandQueue&)            = delete;
        PooledCommandQueue& operator=(const PooledCommandQueue&) = delete;

        CommandQueue& Get() { return m_Queue; }

      private:
        Engine& m_Engine;
        CommandQueue& m_Queue;
    };

    template <typename... T> inline EntityIterator<Entity, T...> Engine::GetEntityIterator()
    {
        return EntityIterator<Entity, T...>(GetArchetypes(ComponentList::Create<T...>(), false));
    }

    template <typename... T> inline Entity Engine::CreateEntityFromComponents(const T&... components)
    {
        auto data = CombineBytesById(components...);
        return CreateEntity(ComponentList::Create<T...>(), &data[0]);
    }

    template <typename... T> inline std::vector<Archetype*> Engine::GetArchetypes(bool allowEmpty)
    {
        return GetArchetypes(ComponentFilter::Create<T...>(), allowEmpty);
    }

    template <typename T> inline void Engine::AddComponent(Entity& entity) { AddComponent(entity, T::GetType()); }

    template <typename T> inline void Engine::AddComponent(Entity& entity, const T& component)
    {
        AddComponent(entity, T::GetType(), ToBytes(component));
    }

    template <typename T> inline void Engine::RemoveComponent(Entity& entity) { RemoveComponent(entity, T::GetType()); }

    template <typename T> inline T& Engine::GetComponent(const Entity& entity)
    {
        ECS_ASSERT(IsAlive(entity));
        const auto& loc = m_EntityLocations[entity.index];
        return GetArchetype(loc.archetype).GetComponent<T>(loc.chunk, loc.position);
    }

    inline bool Engine::IsAlive(const Entity& entity) const
    {
        return entity.id != NullEntityId && entity.index < m_EntityLocations.size() && m_EntityLocations[entity.index].entityId == entity.id;
    }

    template <typename T> inline OptionalRef<T> Engine::TryGetComponent(const Entity& entity)
    {
        if (!IsAlive(entity))
            return std::nullopt;
        const auto& loc = m_EntityLocations[entity.index];
        return GetArchetype(loc.archetype).TryGetComponent<T>(loc.chunk, loc.position);
    }

    template <typename T> inline T* Engine::AddSystem()
    {
        m_Systems.push_back(std::make_shared<T>());
        auto system      = (T*)m_Systems[m_Systems.size() - 1].get();
        system->m_Engine = this;
        system->Init();
        return system;
    }
} // namespace EVA::ECS
