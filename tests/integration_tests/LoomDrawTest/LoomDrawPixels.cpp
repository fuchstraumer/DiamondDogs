#include "LoomDrawPixels.hpp"
#include "LoomDrawPasses.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>

namespace
{
    using namespace loom_draw;

    constexpr int32_t k_Tolerance = 1;

    // Twice the signed area of (a, b, p), in NDC: positive when p is left of a->b (counterclockwise, Y-up)
    float EdgeFunction(const std::array<float, 4u>& a, const std::array<float, 4u>& b, float x, float y) noexcept
    {
        return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
    }

    // The distance from (x, y) to the triangle's nearest edge, negative outside
    float InsideDistance(float x, float y) noexcept
    {
        float nearest = 1.0e9f;

        for (size_t edge = 0u; edge < 3u; ++edge)
        {
            const std::array<float, 4u>& a = k_Triangle[edge];
            const std::array<float, 4u>& b = k_Triangle[(edge + 1u) % 3u];
            const float length = std::hypot(b[0] - a[0], b[1] - a[1]);
            nearest = std::min(nearest, EdgeFunction(a, b, x, y) / length);
        }

        return nearest;
    }

    int32_t UnormByte(float value) noexcept
    {
        return static_cast<int32_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    }
}

namespace loom_draw
{

    std::optional<std::array<int32_t, 4u>> ExpectedLit(int32_t x, int32_t y, int32_t size) noexcept
    {
        const float edgeMargin = 2.0f / static_cast<float>(size);

        const float ndcX = (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
        const float ndcY = 1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * 2.0f;
        const float inside = InsideDistance(ndcX, ndcY);

        if (std::abs(inside) < edgeMargin)
        {
            return std::nullopt;
        }

        if (inside < 0.0f)
        {
            return std::array<int32_t, 4u>{ 0, 0, 0, 255 };
        }

        // GBufferPS: albedo (uv, 0.25) with uv = xy * 0.5 + 0.5, and normal.z = 1
        return std::array<int32_t, 4u>{ UnormByte(ndcX * 0.5f + 0.5f), UnormByte(ndcY * 0.5f + 0.5f), UnormByte(0.25f), 255 };
    }

    std::optional<std::array<int32_t, 4u>> ExpectedFallback([[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                                                              [[maybe_unused]] int32_t size) noexcept
    {
        return std::array<int32_t, 4u>{ UnormByte(k_FallbackColor[0]), UnormByte(k_FallbackColor[1]),
                                        UnormByte(k_FallbackColor[2]), UnormByte(k_FallbackColor[3]) };
    }

    int32_t CheckPixels(std::span<const std::byte> bytes, int32_t size, std::string_view name,
                        std::optional<std::array<int32_t, 4u>> (*expected)(int32_t, int32_t, int32_t))
    {
        if (bytes.size() < static_cast<size_t>(size) * static_cast<size_t>(size) * 4u)
        {
            std::cerr << std::format("{}: the readback failed\n", name);
            return 1;
        }

        int32_t checked = 0;
        int32_t covered = 0;
        int32_t mismatches = 0;

        for (int32_t y = 0; y < size; ++y)
        {
            for (int32_t x = 0; x < size; ++x)
            {
                const std::optional<std::array<int32_t, 4u>> want = expected(x, y, size);

                if (!want.has_value())
                {
                    continue;
                }

                const size_t offset = (static_cast<size_t>(y) * size + static_cast<size_t>(x)) * 4u;
                std::array<int32_t, 4u> got{};
                bool same = true;

                for (size_t channel = 0u; channel < 4u; ++channel)
                {
                    got[channel] = std::to_integer<int32_t>(bytes[offset + channel]);
                    same = same && std::abs(got[channel] - (*want)[channel]) <= k_Tolerance;
                }

                ++checked;
                covered += (*want)[0] != 0 || (*want)[1] != 0 ? 1 : 0;

                if (same)
                {
                    continue;
                }

                if (mismatches < 8)
                {
                    std::cerr << std::format("{} pixel ({}, {}): expected ({}, {}, {}, {}), got ({}, {}, {}, {})\n", name, x, y,
                                             (*want)[0], (*want)[1], (*want)[2], (*want)[3], got[0], got[1], got[2], got[3]);
                }

                ++mismatches;
            }
        }

        if (mismatches != 0)
        {
            std::cerr << std::format("{}: {} of {} pixels differ from the CPU\n", name, mismatches, checked);
            return 1;
        }

        std::cout << std::format("{}: {} pixels match the CPU ({} inside the triangle)\n", name, checked, covered);
        return 0;
    }

}
