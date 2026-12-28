#include "TestTerrain.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace
{
    // Bilinear noise with one random value per lattice point.
    void AddNoise(std::mt19937& engine, int32_t width, int32_t height, int32_t period, float amplitude, std::vector<float>& io_field);
}

namespace test_terrain
{
    Terrain MakeTerrain(uint32_t seed)
    {
        std::mt19937 engine{ seed * 7919u + 1u };
        const auto pick = [&engine](int32_t low, int32_t high)
        {
            return std::uniform_int_distribution<int32_t>{ low, high }(engine);
        };
        Terrain terrain{ .Width = pick(10, 90), .Height = pick(10, 90) };
        const size_t count = static_cast<size_t>(terrain.Width) * static_cast<size_t>(terrain.Height);
        const float base = static_cast<float>(pick(-50, 4000));
        const float relief = (seed % 5u == 4u) ? 0.02f : static_cast<float>(pick(1, 800));
        terrain.GroundH.assign(count, base);
        terrain.SedimentH.assign(count, 0.0f);
        terrain.IceH.assign(count, 0.0f);
        AddNoise(engine, terrain.Width, terrain.Height, 16, relief, terrain.GroundH);
        AddNoise(engine, terrain.Width, terrain.Height, 5, relief * 0.4f, terrain.GroundH);
        AddNoise(engine, terrain.Width, terrain.Height, 1, relief * 0.1f, terrain.GroundH);
        AddNoise(engine, terrain.Width, terrain.Height, 7, 4.0f, terrain.SedimentH);

        if (seed % 3u == 1u)
        {
            AddNoise(engine, terrain.Width, terrain.Height, 9, 3.0f, terrain.IceH);
        }

        const float quantum = std::array{ 0.0f, relief * 0.1f, 0.0f, 1.0f }[seed % 4u];

        for (float& height : terrain.GroundH)
        {
            height = (quantum > 0.0f) ? (std::round(height / quantum) * quantum) : height;
        }

        terrain.IsSeed.assign(count, 0u);
        terrain.WaterSource.assign(count, 0.0f);
        terrain.RockLayer.assign(count, 0u);
        terrain.StrataIndex.assign(count, 0u);
        terrain.FillIndex.assign(count, 0u);
        terrain.PrevOutlet.assign(count, 0u);
        const float rain = (seed % 2u == 0u) ? 1.0e6f : 2.0e4f;

        for (size_t i = 0u; i < count; ++i)
        {
            const int32_t x = static_cast<int32_t>(i % static_cast<size_t>(terrain.Width));
            const int32_t y = static_cast<int32_t>(i / static_cast<size_t>(terrain.Width));
            const bool border = (x == 0) || (y == 0) || (x + 1 == terrain.Width) || (y + 1 == terrain.Height);
            const bool wall = border && (seed % 7u == 2u) && (x != terrain.Width / 2);
            terrain.GroundH[i] = wall ? 1.0e5f : terrain.GroundH[i];
            terrain.IceH[i] = std::max(terrain.IceH[i], 0.0f);
            terrain.SedimentH[i] = std::max(terrain.SedimentH[i], 0.0f);
            terrain.IsSeed[i] = (border || (terrain.GroundH[i] < 0.0f)) ? 1u : 0u;
            terrain.WaterSource[i] = rain * (0.5f + (static_cast<float>(engine() % 1000u) * 0.001f));
            terrain.PrevOutlet[i] = (engine() % 16u == 0u) ? 1u : 0u;
        }

        return terrain;
    }
}

namespace
{
    void AddNoise(std::mt19937& engine, int32_t width, int32_t height, int32_t period, float amplitude, std::vector<float>& io_field)
    {
        const int32_t columns = (width / period) + 2;
        const int32_t rows = (height / period) + 2;
        std::vector<float> lattice(static_cast<size_t>(columns) * static_cast<size_t>(rows), 0.0f);

        for (float& value : lattice)
        {
            value = std::uniform_real_distribution<float>{ -amplitude, amplitude }(engine);
        }

        for (int32_t y = 0; y < height; ++y)
        {
            for (int32_t x = 0; x < width; ++x)
            {
                const size_t corner = (static_cast<size_t>(y / period) * static_cast<size_t>(columns)) + static_cast<size_t>(x / period);
                const float tx = static_cast<float>(x % period) / static_cast<float>(period);
                const float ty = static_cast<float>(y % period) / static_cast<float>(period);
                const float top = std::lerp(lattice[corner], lattice[corner + 1u], tx);
                const float bottom = std::lerp(lattice[corner + static_cast<size_t>(columns)], lattice[corner + static_cast<size_t>(columns) + 1u], tx);
                io_field[(static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)] += std::lerp(top, bottom, ty);
            }
        }
    }
}
