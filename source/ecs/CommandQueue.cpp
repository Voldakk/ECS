#pragma once

#include "CommandQueue.hpp"

#include "Engine.hpp"

namespace EVA::ECS
{
    CommandQueue::CommandQueue(Engine& engine) : m_Engine(engine), m_Data(DefaultCommandQueueSize) {}

    Entity CommandQueue::CreateEntity(const ComponentList& components)
    {
        m_Commands.emplace_back(Command(CommandType::CreateEntity, components, m_DataIndex));
        Entity entity = m_Engine.CreateEntityPlaceholder();
        AddData(entity);
        return entity;
    }

    Entity CommandQueue::CreateEntityFromComponentsInternal(const ComponentList& components)
    {
        m_Commands.emplace_back(Command(CommandType::CreateEntityFromComponents, components, m_DataIndex));
        Entity entity = m_Engine.CreateEntityPlaceholder();
        AddData(entity);
        return entity;
    }

    void CommandQueue::DestroyEntity(const Entity& entity)
    {
        m_Commands.emplace_back(Command(CommandType::DestroyEntity, ComponentList(), m_DataIndex));
        AddData(entity);
    }

    void CommandQueue::AddFunctionCall(FunctionCall func, Entity entity)
    {
        m_Commands.emplace_back(Command(CommandType::FunctionCall, ComponentList(), m_DataIndex));
        AddData(func);
        AddData(entity);
    }

    void CommandQueue::AddFunctionCall2(FunctionCall2 func, Entity entity1, Entity entity2)
    {
        m_Commands.emplace_back(Command(CommandType::FunctionCall2, ComponentList(), m_DataIndex));
        AddData(func);
        AddData(entity1);
        AddData(entity2);
    }

    void CommandQueue::Execute()
    {
        for (const auto& command : m_Commands)
        {
            switch (command.type)
            {
                case CommandType::CreateEntity:
                {
                    Entity entity = *FromBytes<Entity>(&m_Data[command.dataIndex]);
                    m_Engine.CreateEntityFromPlaceholder(entity, command.components);
                    break;
                }
                case CommandType::CreateEntityFromComponents:
                {
                    Entity entity = *FromBytes<Entity>(&m_Data[command.dataIndex]);
                    m_Engine.CreateEntityFromPlaceholder(entity, command.components, &m_Data[command.dataIndex] + sizeof(Entity));
                    break;
                }
                case CommandType::DestroyEntity:
                {
                    m_Engine.DeleteEntity(*FromBytes<Entity>(&m_Data[command.dataIndex]));
                    break;
                }
                case CommandType::AddComponent:
                {
                    Entity entity = *FromBytes<Entity>(&m_Data[command.dataIndex]);
                    m_Engine.AddComponent(entity, *command.components.begin(), &m_Data[command.dataIndex + sizeof(Entity)]);
                    break;
                }
                case CommandType::FunctionCall:
                {
                    auto func     = *FromBytes<FunctionCall>(&m_Data[command.dataIndex]);
                    Entity entity = *FromBytes<Entity>(&m_Data[command.dataIndex + sizeof(FunctionCall)]);
                    func(m_Engine, entity);
                    break;
                }
                case CommandType::FunctionCall2:
                {
                    auto func      = *FromBytes<FunctionCall2>(&m_Data[command.dataIndex]);
                    Entity entity1 = *FromBytes<Entity>(&m_Data[command.dataIndex + sizeof(FunctionCall2)]);
                    Entity entity2 = *FromBytes<Entity>(&m_Data[command.dataIndex + sizeof(FunctionCall2) + sizeof(Entity)]);
                    func(m_Engine, entity1, entity2);
                    break;
                }
            }
        }

        Clear();
    }

    void CommandQueue::Clear()
    {
        m_Commands.clear();
        m_DataIndex = 0;
    }
} // namespace EVA::ECS
