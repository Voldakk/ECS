#include "Engine.hpp"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <unordered_map>

namespace EVA::ECS
{
    namespace
    {
        constexpr uint32_t SnapshotMagic   = 0x53434545; // "EECS"
        constexpr uint32_t SnapshotVersion = 1;

        class SnapshotWriter
        {
            std::vector<Byte>& m_Out;

          public:
            explicit SnapshotWriter(std::vector<Byte>& out) : m_Out(out) {}

            template <typename T> void Write(const T& value)
            {
                static_assert(std::is_trivially_copyable_v<T>);
                WriteBytes(ToBytes(value), sizeof(T));
            }

            void WriteBytes(const Byte* data, size_t size) { m_Out.insert(m_Out.end(), data, data + size); }
        };

        // Every read is bounds checked; after the first failed read, `ok` stays false and reads return zeroes
        class SnapshotReader
        {
            std::span<const Byte> m_Data;
            size_t m_Pos = 0;

          public:
            bool ok = true;

            explicit SnapshotReader(std::span<const Byte> data) : m_Data(data) {}

            template <typename T> T Read()
            {
                static_assert(std::is_trivially_copyable_v<T>);
                T value {};
                if (const Byte* bytes = ReadBytes(sizeof(T)))
                {
                    std::memcpy(&value, bytes, sizeof(T));
                }
                return value;
            }

            // Points into the data; nullptr (and !ok) if fewer than `size` bytes are left
            const Byte* ReadBytes(size_t size)
            {
                if (!ok || size > m_Data.size() - m_Pos)
                {
                    ok = false;
                    return nullptr;
                }
                const Byte* bytes = m_Data.data() + m_Pos;
                m_Pos += size;
                return bytes;
            }

            bool AtEnd() const { return m_Pos == m_Data.size(); }
        };
    } // namespace

    Engine::Engine() : m_EntityIdCounter(NullEntityId + 1), m_EntityCount(0) {}

    Entity Engine::CreateEntity() { return CreateEntity(ComponentList()); }

    Entity Engine::CreateEntity(const ComponentList& components) { return CreateEntity(components, nullptr); }

    Index Engine::AllocateLocationIndex()
    {
        // Caller holds m_AllocationMutex
        if (!m_FreeEntetyLocationIndices.empty())
        {
            const Index index = m_FreeEntetyLocationIndices.back();
            m_FreeEntetyLocationIndices.pop_back();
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
        m_FreeEntetyLocationIndices.push_back(entity.index);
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

    std::span<std::unique_ptr<CommandQueue>> Engine::AcquireQueues(size_t count)
    {
        const size_t first = m_QueuesInUse;
        m_QueuesInUse += count;
        while (m_QueuePool.size() < m_QueuesInUse)
        {
            m_QueuePool.push_back(std::make_unique<CommandQueue>(*this));
        }
        // A moved engine keeps its pool, whose queues still point at the engine they were made for
        for (size_t i = first; i < m_QueuesInUse; ++i)
        {
            if (!m_QueuePool[i]->BelongsTo(*this))
            {
                m_QueuePool[i] = std::make_unique<CommandQueue>(*this);
            }
        }
        return std::span(m_QueuePool).subspan(first, count);
    }

    void Engine::ReleaseQueues(size_t count)
    {
        ECS_ASSERT(count <= m_QueuesInUse);
        m_QueuesInUse -= count;
        for (size_t i = m_QueuesInUse; i < m_QueuesInUse + count; ++i)
        {
            m_QueuePool[i]->Clear();
        }
    }

    void Engine::ClearEntities()
    {
        std::scoped_lock lock(*m_AllocationMutex);
        m_EntityIdCounter   = NullEntityId + 1;
        m_EntityCount       = 0;
        m_NextLocationIndex = 0;
        m_EntityLocations.clear();
        m_FreeEntetyLocationIndices.clear();
        m_ArchetypeMap.clear();
        m_Archetypes.clear();
    }

    // Snapshot layout (all integers 64-bit unless noted, native byte order):
    //   magic (u32), version (u32)
    //   component type count, then per type: size, name length, name bytes
    //   id counter, next location index, location slot count, the entity id in every slot (0 = free),
    //   free list length, the free list (bottom of the stack first)
    //   archetype count, then per archetype in creation order: component count, component type ids (ascending), chunk
    //   count, active chunk index, entity count, then every entity in iteration order: its Entity (id, index) followed by
    //   its components in type id order (the order of the list before)
    bool Engine::Serialize(std::vector<Byte>& out, const ComponentList& exclude) const
    {
        std::scoped_lock lock(*m_AllocationMutex);

        Index stored = 0;
        for (const auto& archetype : m_Archetypes)
        {
            stored += archetype.EntityCount();
        }
        if (stored != m_EntityCount)
        {
            return false; // Placeholders are waiting for their command queue
        }

        // Slots of the entities left out, in iteration order
        std::vector<Index> excluded;
        std::vector<bool> isExcluded(m_EntityLocations.size(), false);
        for (const auto& archetype : m_Archetypes)
        {
            if (!exclude.ContainsAny(archetype.GetComponents()))
            {
                continue;
            }
            for (Index c = 0; c <= archetype.ActiveChunkIndex(); c++)
            {
                auto& chunk = *archetype.m_Chunks[c];
                for (Index i = 0; i < chunk.Count(); i++)
                {
                    const Index index = chunk.GetEntity(i).index;
                    excluded.push_back(index);
                    isExcluded[index] = true;
                }
            }
        }

        std::vector<Byte> data;
        SnapshotWriter w(data);
        w.Write(SnapshotMagic);
        w.Write(SnapshotVersion);

        // The component types: another build matches them to its own by name (it may number them differently), and
        // refuses the snapshot instead of misreading it if one is missing or has another size
        const uint64_t typeCount = ComponentMap::s_IdCounter;
        w.Write(typeCount);
        for (uint64_t t = 0; t < typeCount; t++)
        {
            const auto& info            = ComponentMap::s_Info[t];
            const std::string_view name = info.name ? info.name : "";
            w.Write<uint64_t>(info.size);
            w.Write<uint64_t>(name.size());
            w.WriteBytes(reinterpret_cast<const Byte*>(name.data()), name.size());
        }

        w.Write<uint64_t>(m_EntityIdCounter);
        w.Write<uint64_t>(m_NextLocationIndex);
        w.Write<uint64_t>(m_EntityLocations.size());
        for (Index i = 0; i < m_EntityLocations.size(); i++)
        {
            w.Write<uint64_t>(isExcluded[i] ? NullEntityId : m_EntityLocations[i].entityId);
        }

        w.Write<uint64_t>(m_FreeEntetyLocationIndices.size() + excluded.size());
        for (const Index index : m_FreeEntetyLocationIndices)
        {
            w.Write<uint64_t>(index);
        }
        for (const Index index : excluded)
        {
            w.Write<uint64_t>(index);
        }

        w.Write<uint64_t>(m_Archetypes.size());
        for (const auto& archetype : m_Archetypes)
        {
            const auto& components = archetype.GetComponents();
            w.Write<uint64_t>(components.Count());
            for (const auto type : components)
            {
                w.Write<uint64_t>(type.Get());
            }

            if (exclude.ContainsAny(components))
            {
                // Kept, empty, so the archetypes after it keep their place in the order
                w.Write<uint64_t>(1); // Chunks
                w.Write<uint64_t>(0); // Active chunk
                w.Write<uint64_t>(0); // Entities
                continue;
            }

            w.Write<uint64_t>(archetype.ChunkCount());
            w.Write<uint64_t>(archetype.ActiveChunkIndex());
            w.Write<uint64_t>(archetype.EntityCount());

            // Archetypes are dense: every chunk before the active one is full, and the entities are in iteration order
            const auto& info = archetype.GetInfo();
            for (Index c = 0; c <= archetype.ActiveChunkIndex(); c++)
            {
                auto& chunk = *archetype.m_Chunks[c];
                for (Index i = 0; i < chunk.Count(); i++)
                {
                    for (Index k = 0; k < info.componentInfo.size(); k++)
                    {
                        w.WriteBytes(chunk.GetComponent(k, i), info.componentInfo[k].size);
                    }
                }
            }
        }

        out.insert(out.end(), data.begin(), data.end());
        return true;
    }

    bool Engine::Deserialize(std::span<const Byte> data, bool notifySystems)
    {
        if (!m_Archetypes.empty() || !m_EntityLocations.empty() || !m_FreeEntetyLocationIndices.empty() || m_EntityCount != 0 || m_NextLocationIndex != 0)
        {
            return false;
        }

        auto fail = [this]()
        {
            ClearEntities();
            return false;
        };

        SnapshotReader r(data);
        if (r.Read<uint32_t>() != SnapshotMagic || r.Read<uint32_t>() != SnapshotVersion)
        {
            return fail();
        }

        // The snapshot's component types, matched to this build's. A type's id is the order it was registered in, which
        // follows static initialization, so another build of the same components can number them differently.
        // - A snapshot whose type table is this build's (always so between processes of one build) keeps its ids.
        // - Otherwise each type is matched by name: one with a name used by more than one type (in either table), one
        //   this build doesn't have, or one with another size stays unmatched. Only an archetype that uses an unmatched
        //   type refuses the snapshot.
        const auto typeCount = r.Read<uint64_t>();
        if (!r.ok || typeCount > data.size() / (2 * sizeof(uint64_t)))
        {
            return fail();
        }

        const uint64_t ownCount = ComponentMap::s_IdCounter;
        auto ownName            = [](uint64_t t) { return std::string_view(ComponentMap::s_Info[t].name ? ComponentMap::s_Info[t].name : ""); };

        std::vector<std::string_view> names(typeCount);
        std::vector<uint64_t> sizes(typeCount);
        bool sameTypes = typeCount == ownCount;
        for (uint64_t t = 0; t < typeCount; t++)
        {
            sizes[t]           = r.Read<uint64_t>();
            const auto nameLen = r.Read<uint64_t>();
            const Byte* name   = r.ReadBytes(nameLen);
            if (!name)
            {
                return fail();
            }
            names[t] = std::string_view(reinterpret_cast<const char*>(name), nameLen);
            sameTypes &= t < ownCount && names[t] == ownName(t) && sizes[t] == ComponentMap::s_Info[t].size;
        }

        std::vector<std::optional<ComponentType>> types(typeCount); // This build's type for each of the snapshot's
        if (sameTypes)
        {
            for (uint64_t t = 0; t < typeCount; t++)
            {
                types[t] = ComponentType(t);
            }
        }
        else
        {
            std::unordered_map<std::string_view, uint64_t> ownByName, nameCount;
            for (uint64_t t = 0; t < ownCount; t++)
            {
                ownByName[ownName(t)] = t;
                nameCount[ownName(t)] += 2; // Counted twice, so a name in both tables once each ends up at 3
            }
            for (uint64_t t = 0; t < typeCount; t++)
            {
                nameCount[names[t]] += 1;
            }
            for (uint64_t t = 0; t < typeCount; t++)
            {
                const auto own = ownByName.find(names[t]);
                if (nameCount[names[t]] == 3 && own != ownByName.end() && ComponentMap::s_Info[own->second].size == sizes[t])
                {
                    types[t] = ComponentType(own->second);
                }
            }
        }

        // Every stored entity starts with its Entity, read as this build's
        if (std::ranges::find(types, std::optional(Entity::GetType())) == types.end())
        {
            return fail();
        }

        const auto idCounter     = r.Read<uint64_t>();
        const auto nextLocation  = r.Read<uint64_t>();
        const auto locationCount = r.Read<uint64_t>();
        if (!r.ok || locationCount > nextLocation || locationCount > data.size() / sizeof(uint64_t))
        {
            return fail();
        }

        std::vector<EntityId> slotIds(locationCount);
        for (auto& id : slotIds)
        {
            id = r.Read<uint64_t>();
            if (id >= idCounter)
            {
                return fail();
            }
        }

        const auto freeCount = r.Read<uint64_t>();
        if (!r.ok || freeCount > locationCount)
        {
            return fail();
        }
        std::vector<Index> freeList(freeCount);
        std::vector<bool> isFree(locationCount, false);
        for (auto& index : freeList)
        {
            index = r.Read<uint64_t>();
            if (!r.ok || index >= locationCount || slotIds[index] != NullEntityId || isFree[index])
            {
                return fail();
            }
            isFree[index] = true;
        }

        m_EntityLocations.assign(locationCount, EntityLocation(0, 0, 0, NullEntityId));

        const auto archetypeCount = r.Read<uint64_t>();
        if (!r.ok)
        {
            return fail();
        }

        Index entityCount = 0;
        std::vector<ComponentType> storedOrder;
        std::vector<size_t> storedAt;
        std::vector<Byte> reorderBuffer;
        for (uint64_t a = 0; a < archetypeCount; a++)
        {
            const auto componentCount = r.Read<uint64_t>();
            if (!r.ok || componentCount > typeCount)
            {
                return fail();
            }

            // The components in the snapshot's order, which is the order of their bytes in a stored entity
            ComponentList components;
            storedOrder.clear();
            for (uint64_t c = 0; c < componentCount; c++)
            {
                const auto id = r.Read<uint64_t>();
                if (!r.ok || id >= typeCount || !types[id] || *types[id] == Entity::GetType() || components.Contains(*types[id]))
                {
                    return fail();
                }
                components.Add(*types[id]);
                storedOrder.push_back(*types[id]);
            }
            if (GetArchetypeIndex(components))
            {
                return fail(); // The same archetype twice
            }

            // Chunks outlive their entities, so the count can't be checked against the entities; the cap only stops a
            // corrupt snapshot from allocating without bound (MaxChunks of DefaultChunkSize is 4 GB)
            constexpr uint64_t MaxChunks = 32768;
            const auto chunkCount        = r.Read<uint64_t>();
            const auto activeChunk       = r.Read<uint64_t>();
            const auto count             = r.Read<uint64_t>();
            if (!r.ok || chunkCount == 0 || chunkCount > MaxChunks || activeChunk >= chunkCount)
            {
                return fail();
            }

            Archetype& archetype       = CreateArchetype(components);
            const Index archetypeIndex = m_Archetypes.size() - 1;
            const auto& info           = archetype.GetInfo();
            const size_t entitySize    = info.entitySize; // The same in both orders: the sizes match
            archetype.ReserveChunks(chunkCount);

            // Where each of this archetype's components (in this build's order) is in a stored entity. The orders differ
            // only if the snapshot's build numbered the types differently.
            bool reordered = false;
            storedAt.assign(info.componentInfo.size(), 0);
            for (size_t k = 1, offset = sizeof(Entity); k <= storedOrder.size(); k++)
            {
                const auto& type = storedOrder[k - 1];
                const auto own   = *info.GetComponentIndex(type);
                storedAt[own]    = offset;
                offset += info.componentInfo[own].size;
                reordered |= own != k;
            }
            if (reordered)
            {
                reorderBuffer.resize(entitySize - sizeof(Entity));
            }

            for (uint64_t i = 0; i < count; i++)
            {
                const Byte* bytes = r.ReadBytes(entitySize);
                if (!bytes)
                {
                    return fail();
                }

                const Byte* componentBytes = bytes + sizeof(Entity);
                if (reordered)
                {
                    Byte* out = reorderBuffer.data();
                    for (size_t k = 1; k < info.componentInfo.size(); k++)
                    {
                        std::memcpy(out, bytes + storedAt[k], info.componentInfo[k].size);
                        out += info.componentInfo[k].size;
                    }
                    componentBytes = reorderBuffer.data();
                }

                Entity entity;
                std::memcpy(&entity, bytes, sizeof(Entity));

                // It must be the live entity in its slot, and that slot must not have been filled already
                if (entity.id == NullEntityId || entity.index >= locationCount || slotIds[entity.index] != entity.id ||
                    m_EntityLocations[entity.index].entityId != NullEntityId)
                {
                    return fail();
                }

                auto [chunk, position] = archetype.CreateEntity(entity, componentBytes);
                m_EntityLocations[entity.index] = EntityLocation(archetypeIndex, chunk, position, entity.id);
                entityCount++;
            }

            // Filled in the original order, the chunks come out as they were
            if (archetype.ChunkCount() != chunkCount || archetype.ActiveChunkIndex() != activeChunk)
            {
                return fail();
            }
        }

        if (!r.ok || !r.AtEnd())
        {
            return fail();
        }

        // Every live slot got its entity
        for (Index i = 0; i < locationCount; i++)
        {
            if (m_EntityLocations[i].entityId != slotIds[i])
            {
                return fail();
            }
        }

        {
            std::scoped_lock lock(*m_AllocationMutex);
            m_EntityIdCounter           = idCounter;
            m_NextLocationIndex         = nextLocation;
            m_FreeEntetyLocationIndices = std::move(freeList);
            m_EntityCount               = entityCount;
        }

        if (notifySystems && !m_Systems.empty())
        {
            // Collected first: a callback may create entities or move this one to another archetype
            std::vector<Entity> entities;
            entities.reserve(entityCount);
            for (auto& archetype : m_Archetypes)
            {
                for (Index c = 0; c <= archetype.ActiveChunkIndex(); c++)
                {
                    auto& chunk = *archetype.m_Chunks[c];
                    for (Index i = 0; i < chunk.Count(); i++)
                    {
                        entities.push_back(chunk.GetEntity(i));
                    }
                }
            }

            for (const auto& entity : entities)
            {
                for (auto& system : m_Systems)
                {
                    system->OnEntityCreated(entity);
                }
            }
        }

        return true;
    }
} // namespace EVA::ECS
