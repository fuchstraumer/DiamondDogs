#pragma once
#ifndef DIAMOND_DOGS_SCENE_GBUFFER_LAYOUT_HPP
#define DIAMOND_DOGS_SCENE_GBUFFER_LAYOUT_HPP
#include <cstdint>

// The C++ mirror of assets/shaders/shading/scene/SceneGBuffer.slang. Change both together.
namespace scene
{
    constexpr uint32_t k_ClassBits = 5u;
    constexpr uint32_t k_ClassMask = (1u << k_ClassBits) - 1u;

    constexpr uint32_t k_ClassSky = 0u;
    constexpr uint32_t k_ClassStandard = 1u;

    constexpr uint32_t k_FlagReactive = 1u << 5u;
    constexpr uint32_t k_FlagReceivesDecals = 1u << 6u;

    constexpr uint32_t k_TileSize = 8u;
    constexpr uint32_t k_TileListCount = 2u;
    constexpr uint32_t k_MaxTilesPerList = 524288u;

    // Per list: the count, then the three group counts of the indirect dispatch.
    constexpr uint32_t k_TileArgsStride = 4u;
}

#endif // !DIAMOND_DOGS_SCENE_GBUFFER_LAYOUT_HPP
