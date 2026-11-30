#pragma once

#include "Component.hpp"
#include "Core.hpp"

#include <functional>

namespace EVA::ECS
{
    class Engine;

    class CommandQueue
    {
        enum class CommandType
        {
            CreateEntity,
            CreateEntityFromComponents,
            DestroyEntity,
            AddComponent,
            FunctionCall,
            FunctionCall2,
        };

        using FunctionCall  = void(*)(Engine&, Entity);
        using FunctionCall2 = void(*)(Engine&, Entity, Entity);

        struct Command
        {
            CommandType type;
            ComponentList components;
            Index dataIndex;
            Command(CommandType _type, ComponentList _components, Index _dataIndex)
            : type(_type), components(std::move(_components)), dataIndex(_dataIndex)
            {
            }
        };

      public:
        CommandQueue(Engine& engine);
        Entity CreateEntity(const ComponentList& components);

        template <typename... T> Entity CreateEntityFromComponents(const T&... components);

        void DestroyEntity(const Entity& entity);


        template <typename T> void AddComponent(const Entity& entity, const T& component);

        void AddFunctionCall(FunctionCall func, Entity entity);
        void AddFunctionCall2(FunctionCall2 func, Entity entity1, Entity entity2);

        void Execute();
        void Clear();

        bool BelongsTo(const Engine& engine) const { return &m_Engine == &engine; }

      private:
        template <typename... T> void AddData(const T&... items);
        template <typename... T> void AddComponentData(const T&... items);

        Entity CreateEntityFromComponentsInternal(const ComponentList& components);

        Engine& m_Engine;
        std::vector<Command> m_Commands;
        std::vector<Byte> m_Data;
        Index m_DataIndex = 0;
    };

    template <typename... T> Entity CommandQueue::CreateEntityFromComponents(const T&... components)
    {
        const auto list = ComponentList::Create<T...>();
        Entity entity = CreateEntityFromComponentsInternal(list);
        AddComponentData(components...);
        return entity;
    }

    template <typename T> void CommandQueue::AddComponent(const Entity& entity, const T& component)
    {
        m_Commands.emplace_back(Command(CommandType::AddComponent, ComponentList::Create<T>(), m_DataIndex));
        AddData(entity);
        AddData(component);
    }

    template <typename... T> void CommandQueue::AddData(const T&... items)
    {
        if (m_DataIndex + SizeOf<T...> > m_Data.size())
        {
            m_Data.resize(m_Data.size() * 2);
        }
        CopyInto(m_Data, m_DataIndex, items...);
    }
    
    template <typename... T> void CommandQueue::AddComponentData(const T&... items)
    {
        if (m_DataIndex + SizeOf<T...> > m_Data.size())
        {
            m_Data.resize(m_Data.size() * 2);
        }
        CombineBytesById(m_Data, m_DataIndex, items...);
    }
} // namespace EVA::ECS
