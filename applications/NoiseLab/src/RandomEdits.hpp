#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_RANDOM_EDITS_HPP
#define DIAMOND_DOGS_NOISE_LAB_RANDOM_EDITS_HPP
#include <cstdint>
#include <random>

namespace graphdoc
{
    class GraphDocument;
}

namespace noise_lab
{

/** Edits a document as a hasty author does: seeds, wires, removals, moves, undo and redo. The same seed gives the same
 * edits. It is a test of images that cc frees while the previews read them. */
class RandomEdits
{
public:
    explicit RandomEdits(uint32_t seed) noexcept;

    void EditOnce(graphdoc::GraphDocument& document);

private:
    // From 0 to count - 1. Not a std distribution, because those differ between standard libraries.
    [[nodiscard]] int32_t pick(int32_t count) noexcept;

    std::mt19937 random;
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_RANDOM_EDITS_HPP
