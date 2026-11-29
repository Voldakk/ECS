#include "Engine.hpp"

#include <cstring>

namespace EVA::ECS
{
    Engine::Engine() : m_EntityIdCounter(NullEntityId + 1), m_EntityCount(0) {}

    Entity Engine::CreateEntity() { return CreateEntity(ComponentList()); }

    Entity Engine::CreateEntity(const ComponentList& components) { return CreateEntity(components, nullptr); }

    Index Engine::AllocateLocationIndex()
    {
        // Caller holds m_AllocationMutex
        if (!m_FreeEntetyLocationIndices.empty())
        {
            const Index index = m_FreeEntetyLocationIndices.top();
            m_FreeEntetyLocationIndices.pop();
            return index;
        }
        return m_NextLocationIndex++;
    }

    void Engine::SetLocation(Index index, const EntityLocation& location)
    {
        if (index >= m_EntityLocations.size())
        {
            m_EntityLocations.resize(index + 1, EntityLocation(0, 0, 0, NullEntityId));
        }
        m_EntityLocations[index] = location;
    }

    Entity Engine::CreateEntity(const ComponentList& components, const Byte* data)
    {
        Entity entity;
        {
            std::scoped_lock lock(*m_AllocationMutex);
            const Index index = AllocateLocationIndex();
            entity            = GetNextEntity();
            entity.index      = index;
        }

        auto [archetypeIndex, archetype] = GetOrCreateArchetype(components);
        auto [chunk, position]           = data == nullptr ? archetype.CreateEntity(entity) : archetype.CreateEntity(entity, data);
        SetLocation(entity.index, EntityLocation(archetypeIndex, chunk, position, entity.id));

        for (auto system : m_Systems)
        {
            system->OnEntityCreated(entity);
        }

        return entity;
    }

    Entity Engine::CreateEntityPlaceholder()
    {
        // Called from worker threads. Only the id and index are reserved here; the location is written when the
        // command queue creates the entity.
        std::scoped_lock lock(*m_AllocationMutex);
        const Index index = AllocateLocationIndex();
        auto entity       = GetNextEntity();
        entity.index      = index;
        return entity;
    }

    void Engine::CreateEntityFromPlaceholder(Entity entity, const ComponentList& components)
    {
        CreateEntityFromPlaceholder(entity, components, nullptr);
    }

    void Engine::CreateEntityFromPlaceholder(Entity entity, const ComponentList& components, const Byte* data)
    {
        auto [archetypeIndex, archetype] = GetOrCreateArchetype(components);
        auto [chunk, position]           = data == nullptr ? archetype.CreateEntity(entity) : archetype.CreateEntity(entity, data);
        SetLocation(entity.index, EntityLocation(archetypeIndex, chunk, position, entity.id));

        for (auto system : m_Systems)
        {
            system->OnEntityCreated(entity);
        }
    }


    void Engine::DeleteEntity(const Entity& entity)
    {
        if (!IsAlive(entity))
            return;

        // The systems are told while the entity is still alive, so they can read its components (e.g. to free a handle
        // stored in one). Marking it dead first made TryGetComponent return nothing in the callback.
        for (auto system : m_Systems)
        {
            system->OnEntityDestroyed(entity);
        }

        auto& loc    = m_EntityLocations[entity.index];
        loc.entityId = NullEntityId;

        Archetype& archetype = GetArchetype(loc.archetype);
        auto moved           = archetype.DestroyEntity(loc.chunk, loc.position);

        // When the deleted entity was the archetype's last one, "moved" is the deleted entity itself; updating its
        // location would make the dead handle look alive again
        if (moved.index != entity.index)
        {
            m_EntityLocations[moved.index] = EntityLocation(loc.archetype, loc.chunk, loc.position, moved.id);
        }

        std::scoped_lock lock(*m_AllocationMutex);
        m_FreeEntetyLocationIndices.push(entity.index);
        m_EntityCount--;
    }

    std::optional<Index> Engine::GetArchetypeIndex(const ComponentList& components) const
    {
        auto it = m_ArchetypeMap.find(components);
        if (it != m_ArchetypeMap.end())
        {
            return (*it).second;
        }
        else
        {
            return std::nullopt;
        }
    }

    Archetype& Engine::GetArchetype(Index index) { return m_Archetypes[index]; }

    // Both overloads visit archetypes in creation order (the m_Archetypes vector), not m_ArchetypeMap's order. An
    // unordered_map's iteration order depends on its bucket layout, which changes with every archetype ever created, so
    // one extra archetype (an entity type only one process has) reordered iteration over all the others.
    std::vector<Archetype*> Engine::GetArchetypes(const ComponentList& components, bool allowEmpty)
    {
        std::vector<Archetype*> archetypes;
        for (auto& archetype : m_Archetypes)
        {
            if (archetype.GetComponents().Contains(components) && (allowEmpty || archetype.EntityCount() > 0))
            {
                archetypes.push_back(&archetype);
            }
        }
        return archetypes;
    }

    std::vector<Archetype*> Engine::GetArchetypes(const ComponentFilter& filter, bool allowEmpty)
    {
        std::vector<Archetype*> archetypes;
        for (auto& archetype : m_Archetypes)
        {
            if (!allowEmpty && archetype.EntityCount() == 0)
                continue;

            const auto& key = archetype.GetComponents();
            if (!key.Contains(filter.GetCompulsory()))
                continue;

            if (filter.GetExcluded().ContainsAny(key))
                continue;

            archetypes.push_back(&archetype);
        }
        return archetypes;
    }

    void Engine::AddComponent(Entity& entity, ComponentType type) { AddComponent(entity, type, ComponentMap::DefaultData(type)); }

    void Engine::AddComponent(Entity& entity, ComponentType type, const Byte* data)
    {
        if (!IsAlive(entity))
            return;

        const auto& loc = m_EntityLocations[entity.index];
        Archetype& oldArchetype = GetArchetype(loc.archetype);

        // Already there: overwrite the data in place. Moving the entity into its own archetype corrupts its location.
        if (oldArchetype.GetComponents().Contains(type))
        {
            if (data)
            {
                std::memcpy(oldArchetype.GetComponent(type, loc.chunk, loc.position), data, ComponentMap::s_Info[type.Get()].size);
            }
            return;
        }

        ComponentList types = oldArchetype.GetComponents();
        types.Add(type);
        auto [newArchetypeIndex, newArchetype] = GetOrCreateArchetype(types);

        Archetype& archetype = GetArchetype(loc.archetype); // GetOrCreateArchetype may invalidate the refference to archetype

        auto [newChunk, newPosition] = newArchetype.AddEntityAddComponent(archetype, loc.chunk, loc.position, type, data);

        auto moved = archetype.DestroyEntity(loc.chunk, loc.position);

        m_EntityLocations[moved.index]  = EntityLocation(loc.archetype, loc.chunk, loc.position, moved.id);
        m_EntityLocations[entity.index] = EntityLocation(newArchetypeIndex, newChunk, newPosition, entity.id);
    }

    void Engine::RemoveComponent(Entity& entity, ComponentType type)
    {
        if (!IsAlive(entity))
            return;

        const auto& loc = m_EntityLocations[entity.index];
        Archetype& oldArchetype = GetArchetype(loc.archetype);

        if (!oldArchetype.GetComponents().Contains(type))
        {
            return;
        }

        ComponentList types = oldArchetype.GetComponents();
        types.Remove(type);
        auto [newArchetypeIndex, newArchetype] = GetOrCreateArchetype(types);

        Archetype& archetype = GetArchetype(loc.archetype); // GetOrCreateArchetype may invalidate the refference to archetype

        auto [newChunk, newPosition] = newArchetype.AddEntityRemoveComponent(archetype, loc.chunk, loc.position, type);

        auto moved = archetype.DestroyEntity(loc.chunk, loc.position);

        m_EntityLocations[moved.index]  = EntityLocation(loc.archetype, loc.chunk, loc.position, moved.id);
        m_EntityLocations[entity.index] = EntityLocation(newArchetypeIndex, newChunk, newPosition, entity.id);
    }

    Byte* Engine::GetComponent(const Entity& entity, const ComponentType type)
    {
        ECS_ASSERT(IsAlive(entity));
        const auto& loc = m_EntityLocations[entity.index];
        return GetArchetype(loc.archetype).GetComponent(type, loc.chunk, loc.position);
    }

    void Engine::UpdateSystems()
    {
        for (const auto& s : m_Systems)
        {
            s->Update();
        }
    }

    Entity Engine::GetNextEntity()
    {
        m_EntityCount++;
        return Entity(m_EntityIdCounter++);
    }

    Archetype& Engine::CreateArchetype(const ComponentList& components)
    {
        m_Archetypes.emplace_back(components);
        m_ArchetypeMap.emplace(components, m_Archetypes.size() - 1);
        return m_Archetypes[m_Archetypes.size() - 1];
    }

    std::pair<Index, Archetype&> Engine::GetOrCreateArchetype(const ComponentList& components)
    {
        auto index = GetArchetypeIndex(components);
        if (index)
        {
            return std::make_pair(*index, std::reference_wrapper<Archetype>(m_Archetypes[*index]));
        }
        else
        {
            auto& archetype = CreateArchetype(components);
            return std::make_pair(m_Archetypes.size() - 1, std::reference_wrapper<Archetype>(archetype));
        }
    }
} // namespace EVA::ECS
