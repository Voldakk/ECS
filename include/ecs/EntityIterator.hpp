#pragma once

#include <algorithm>
#include <execution>
#include <thread>
#include <vector>

#include "Archetype.hpp"
#include "CommandQueue.hpp"
#include "Component.hpp"
#include "Core.hpp"

#ifndef EVA_ECS_PROFILE_FUNCTION
#define EVA_ECS_PROFILE_FUNCTION()
#endif

#ifndef EVA_ECS_PROFILE_SCOPE
#define EVA_ECS_PROFILE_SCOPE(NAME)
#endif

namespace EVA::ECS
{
    template <typename T> struct ArchtypeCompIndex
    {
        std::optional<Index> index;
    };

    template <typename T> struct index_transform
    {
        using type = ArchtypeCompIndex<T>;
    };

    template <typename T> using index_transform_t = typename index_transform<T>::type;

    using ArchetypeIterator = std::vector<Archetype*>::iterator;

    template <typename... T> class EntityIterator
    {
        using CompIndices = std::tuple<index_transform_t<T>...>;
        using value_type  = std::tuple<optional_ref_transform_t<T>...>;

        struct ChunkInfo
        {
            Index begin;
            Index end;
            Archetype* a;
            ArchetypeChunk* c;
            CompIndices comp_indices;
        };

        std::vector<ChunkInfo> m_Chunks;
        std::vector<Archetype*> m_Archetypes;

      public:
        explicit EntityIterator(std::vector<Archetype*> archetypes) : m_Archetypes(std::move(archetypes))
        {
            Index count = 0;
            CompIndices comp_indices;

            m_Chunks.reserve(m_Archetypes.size());
            for (auto a : m_Archetypes)
            {
                ((std::get<index_transform_t<T>>(comp_indices).index = a->GetInfo().GetComponentIndex(optional_inner_type_t<T>::GetType())), ...);

                for (auto c : a->m_Chunks)
                {
                    if (c->Empty())
                        break;

                    Index begin = count;
                    count += c->Count();

                    m_Chunks.emplace_back(begin, count, a, c.get(), comp_indices);
                }
            }
        }

        Index ArchetypeCount() { return m_Archetypes.size(); }
        Index Count() const
        {
            Index count = 0;
            for (auto& a : m_Archetypes)
            {
                count += a->EntityCount();
            }
            return count;
        }

        bool Empty() const
        {
            for (auto& a : m_Archetypes)
            {
                if (a->EntityCount() > 0)
                    return false;
            }
            return true;
        }

        value_type operator[](Index i) const
        {
            const ChunkInfo* ci = nullptr;
            for (const ChunkInfo& info : m_Chunks)
            {
                if (info.end > i)
                {
                    ci = &info;
                    break;
                }
            }

            const Index index_in_chunk = i - ci->begin;
            return value_type(ci->c->GetComponent<T>(std::get<index_transform_t<T>>(ci->comp_indices).index, index_in_chunk)...);
        }


        class Iterator;
        Iterator begin() { return Iterator(0, m_Chunks); }
        Iterator end() { return Iterator(Count(), m_Chunks); }

        // Splits the entities into at most `num_chunks` contiguous ranges of about equal size, in iteration order, each
        // with at least `min_chunk_size` entities (except when there are fewer in all)
        auto Split(size_t num_chunks, size_t min_chunk_size = MinParallelChunk)
        {
            std::vector<std::pair<Iterator, Iterator>> iterators;
            size_t n = Count();
            if (n == 0)
                return iterators;

            num_chunks = std::clamp<size_t>(n / std::max<size_t>(min_chunk_size, 1), 1, std::max<size_t>(num_chunks, 1));

            // Range sizes differ by at most one
            iterators.reserve(num_chunks);
            for (size_t i = 0; i < num_chunks; ++i)
            {
                iterators.emplace_back(Iterator(i * n / num_chunks, m_Chunks), Iterator((i + 1) * n / num_chunks, m_Chunks));
            }

            return iterators;
        }

        // Runs `func` on every entity, split into ranges by Split. The ranges run in parallel, or on the calling thread
        // when there is only one.
        template <typename Func> void Process(size_t num_chunks, Func&& func)
        {
            auto iterators = Split(num_chunks);
            ForEachRange(iterators,
            [&](auto& range)
            {
                EVA_ECS_PROFILE_SCOPE("Parallel");
                for (auto it = range.first; it != range.second; ++it)
                {
                    func(*it);
                }
            });
        }

        // Like Process, with a command queue per range for structural changes. `func` gets the range's index (ranges are
        // in iteration order) and its queue; the queues are executed in range order after every range is done. The
        // queues come from the engine's pool, so their buffers are reused from call to call. (`EngineT` is Engine; a
        // template parameter only because Engine isn't complete here.)
        template <typename EngineT, typename Func> void ProcessWithCQ(size_t num_chunks, EngineT& engine, Func&& func)
        {
            auto iterators = Split(num_chunks);
            if (iterators.empty())
                return;

            auto queues = engine.AcquireQueues(iterators.size());

            ForEachRange(iterators,
            [&](auto& range)
            {
                EVA_ECS_PROFILE_SCOPE("Parallel");
                const size_t idx = &range - &iterators[0];

                CommandQueue& cq = *queues[idx];
                for (auto it = range.first; it != range.second; ++it)
                {
                    func(idx, cq, *it);
                }
            });

            {
                EVA_ECS_PROFILE_SCOPE("Execure CQ");
                for (auto& cq : queues)
                {
                    cq->Execute();
                }
            }

            engine.ReleaseQueues(iterators.size());
        }

      private:
        template <typename Ranges, typename Func> static void ForEachRange(Ranges& ranges, Func&& func)
        {
            if (ranges.size() <= 1)
            {
                for (auto& range : ranges)
                {
                    func(range);
                }
            }
            else
            {
                // Not par_unseq: that forbids what the bodies do (they lock, and allocate in the command queue)
                std::for_each(std::execution::par, ranges.begin(), ranges.end(), func);
            }
        }

      public:
        class Iterator
        {
            Index m_Index;
            const ChunkInfo* m_CI;
            const std::vector<ChunkInfo>& m_Chunks;

          public:
            const Index& Pos() { return m_Index; }

            void UpdateCI()
            {
                m_CI = nullptr;
                for (const ChunkInfo& info : m_Chunks)
                {
                    if (info.end > m_Index)
                    {
                        m_CI = &info;
                        break;
                    }
                }
            }

            using value_type        = std::tuple<optional_ref_transform_t<T>...>;
            using pointer           = value_type*;
            using reference         = value_type&;
            using difference_type   = Index;
            using iterator_category = std::bidirectional_iterator_tag;

            Iterator(Index index, const std::vector<ChunkInfo>& chunks) : m_Index(index), m_Chunks(chunks) { UpdateCI(); }

            inline bool operator==(const Iterator& other) const { return m_Index == other.m_Index; }
            inline bool operator!=(const Iterator& other) const { return m_Index != other.m_Index; }
            inline bool operator<(const Iterator& other) const { return m_Index < other.m_Index; }
            inline bool operator>(const Iterator& other) const { return m_Index > other.m_Index; }
            inline bool operator<=(const Iterator& other) const { return m_Index <= other.m_Index; }
            inline bool operator>=(const Iterator& other) const { return m_Index >= other.m_Index; }

            inline Iterator& operator++()
            {
                m_Index++;
                if (m_Index >= m_CI->end)
                {
                    m_CI++;
                }

                return *this;
            }

            inline const Iterator operator++(int)
            {
                Iterator temp(*this);
                operator++();
                return temp;
            }

            inline Iterator& operator--()
            {
                m_Index--;
                if (m_Index < m_CI->begin)
                {
                    m_CI--;
                }
                return *this;
            }

            inline Iterator operator--(int)
            {
                Iterator temp(*this);
                operator--();
                return temp;
            }

            inline Iterator& operator+=(difference_type n)
            {
                m_Index += n;
                UpdateCI();
                return *this;
            }

            inline Iterator& operator-=(difference_type n)
            {
                m_Index -= n;
                UpdateCI();
                return *this;
            }

            inline Iterator operator+(difference_type n) const { return Iterator(m_Index + n, m_Chunks); }
            inline Iterator operator-(difference_type n) const { return Iterator(m_Index - n, m_Chunks); }

            inline difference_type operator-(const Iterator& other) const { return m_Index - other.m_Index; }

            inline EntityIterator::value_type operator*() const
            {
                const Index index_in_chunk = m_Index - m_CI->begin;
                return value_type(m_CI->c->GetComponent<T>(std::get<index_transform_t<T>>(m_CI->comp_indices).index, index_in_chunk)...);
            }
        };
    };
} // namespace EVA::ECS
