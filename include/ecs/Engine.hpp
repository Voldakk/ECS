#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <stack>
#include <unordered_map>

#include "Archetype.hpp"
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
        std::stack<Index> m_FreeEntetyLocationIndices;

        ArchetypeMap m_ArchetypeMap;
        std::vector<Archetype> m_Archetypes;

        std::vector<std::shared_ptr<System>> m_Systems;

        Entity GetNextEntity();

        Archetype& CreateArchetype(const ComponentList& components);
        std::pair<Index, Archetype&> GetOrCreateArchetype(const ComponentList& components);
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
