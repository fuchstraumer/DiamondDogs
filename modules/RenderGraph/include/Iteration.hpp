#pragma once
#ifndef DIAMOND_DOGS_LOOM_ITERATION_HPP
#define DIAMOND_DOGS_LOOM_ITERATION_HPP
#include "LoomKeys.hpp"
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace loom
{

    class GraphBuilder;

    // What an AddIterated builder gets for each pass of the family. Family identifies the AddIterated call, so a
    // ResourceRing can tell where a new family starts. 0 is never a family.
    struct Iteration
    {
        uint32_t Index{ 0u };
        uint32_t Count{ 0u };
        uint32_t Family{ 0u };
    };

    // The members of a DeclarePingPong (two) or DeclareRing (N) call: "<key>.0", "<key>.1", and so on. Each member is
    // an ordinary declared resource. Inside an AddIterated builder, iteration i reads Read(it) and writes Write(it),
    // one member further on, so the members take turns. Initial() is the member that the first iteration reads: the
    // pass before the family writes it. Last() is the member that the last Write wrote: the passes after the family
    // read it. A second family on the same ring starts from Last() of the one before it.
    //
    // The ring keeps its place in a small shared state, so copies of one ring agree. It is a build-time helper only:
    // every key it returns is fixed when the builder runs.
    template<typename Kind>
    class ResourceRing
    {
    public:
        [[nodiscard]] ResourceKey<Kind> Initial() const noexcept
        {
            return members[0];
        }

        [[nodiscard]] ResourceKey<Kind> Read(const Iteration& iteration) const noexcept
        {
            enter(iteration);
            return members[slot(iteration.Index)];
        }

        [[nodiscard]] ResourceKey<Kind> Write(const Iteration& iteration) const noexcept
        {
            enter(iteration);
            const size_t written = slot(iteration.Index + 1u);
            state->Latest = written;
            return members[written];
        }

        [[nodiscard]] ResourceKey<Kind> Last() const noexcept
        {
            return members[state->Latest];
        }

        [[nodiscard]] uint32_t Count() const noexcept
        {
            return static_cast<uint32_t>(members.size());
        }

        [[nodiscard]] ResourceKey<Kind> Member(uint32_t index) const noexcept
        {
            return members[index % members.size()];
        }

    private:
        friend class GraphBuilder;

        struct State
        {
            uint32_t Family{ 0u };
            size_t Base{ 0u };
            size_t Latest{ 0u };
        };

        explicit ResourceRing(std::vector<ResourceKey<Kind>> _members)
            : members{ std::move(_members) }, state{ std::make_shared<State>() }
        {
        }

        // The first use in a new family starts that family at the latest member.
        void enter(const Iteration& iteration) const noexcept
        {
            if (iteration.Family != state->Family)
            {
                state->Family = iteration.Family;
                state->Base = state->Latest;
            }
        }

        [[nodiscard]] size_t slot(uint32_t step) const noexcept
        {
            return (state->Base + step) % members.size();
        }

        std::vector<ResourceKey<Kind>> members;
        std::shared_ptr<State> state;
    };

    template<typename Kind>
    using PingPong = ResourceRing<Kind>;

}

#endif // !DIAMOND_DOGS_LOOM_ITERATION_HPP
