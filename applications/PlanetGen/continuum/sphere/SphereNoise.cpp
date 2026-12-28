#include "SphereNoise.hpp"
#include "SphereConstants.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace continuum::sphere
{

using math::Double3;

namespace
{
    double ValueNoise3D(double x, double y, double z, uint32_t seed) noexcept;
}

uint64_t MixSeed64(uint64_t state) noexcept
{
    state += 0x9e3779b97f4a7c15ull;
    state = (state ^ (state >> 30u)) * 0xbf58476d1ce4e5b9ull;
    state = (state ^ (state >> 27u)) * 0x94d049bb133111ebull;
    return state ^ (state >> 31u);
}

double SeedUniform(uint64_t& state) noexcept
{
    state = MixSeed64(state);
    return static_cast<double>(state >> 11u) * (1.0 / 9007199254740992.0);
}

Double3 SeedDirection(uint64_t& state) noexcept
{
    const double z = (2.0 * SeedUniform(state)) - 1.0;
    const double phi = 2.0 * std::numbers::pi * SeedUniform(state);
    const double rho = std::sqrt(std::max(0.0, 1.0 - (z * z)));
    return Double3{ rho * std::cos(phi), rho * std::sin(phi), z };
}

double Fbm3D(const Double3& p, uint32_t seed, int32_t octaves) noexcept
{
    return Fbm3D(p, seed, octaves, k_NoiseGain);
}

double Fbm3D(const Double3& p, uint32_t seed, int32_t octaves, double gain) noexcept
{
    double sum = 0.0;
    double norm = 0.0;
    double amp = 1.0;
    double freq = 1.0;

    for (int32_t o = 0; o < octaves; ++o)
    {
        sum +=
            amp * ValueNoise3D(p.x * freq, p.y * freq, p.z * freq, seed + (static_cast<uint32_t>(o) * 97u));
        norm += amp;
        amp *= gain;
        freq *= k_NoiseLacunarity;
    }

    return (norm > 0.0) ? (sum / norm) : 0.0;
}

namespace
{
    double ValueNoise3D(double x, double y, double z, uint32_t seed) noexcept
    {
        const double fx = std::floor(x);
        const double fy = std::floor(y);
        const double fz = std::floor(z);
        const int32_t ix = static_cast<int32_t>(fx);
        const int32_t iy = static_cast<int32_t>(fy);
        const int32_t iz = static_cast<int32_t>(fz);

        const double tx = x - fx;
        const double ty = y - fy;
        const double tz = z - fz;
        const double ux = tx * tx * tx * ((tx * ((tx * 6.0) - 15.0)) + 10.0);
        const double uy = ty * ty * ty * ((ty * ((ty * 6.0) - 15.0)) + 10.0);
        const double uz = tz * tz * tz * ((tz * ((tz * 6.0) - 15.0)) + 10.0);

        const auto corner = [seed](int32_t cx, int32_t cy, int32_t cz) noexcept -> double
        {
            const uint32_t hx = static_cast<uint32_t>(cx) * 374761393u;
            const uint32_t hy = static_cast<uint32_t>(cy) * 668265263u;
            const uint32_t hz = static_cast<uint32_t>(cz) * 2147483647u;
            uint32_t h = hx ^ hy ^ hz ^ ((seed * 1664525u) + 1013904223u);
            h = (h ^ (h >> 13u)) * 1274126177u;
            h = h ^ (h >> 16u);
            return static_cast<double>(h & 0x00ffffffu) / 16777215.0;
        };

        const double x00 = corner(ix, iy, iz) + ((corner(ix + 1, iy, iz) - corner(ix, iy, iz)) * ux);
        const double x10 =
            corner(ix, iy + 1, iz) + ((corner(ix + 1, iy + 1, iz) - corner(ix, iy + 1, iz)) * ux);
        const double x01 =
            corner(ix, iy, iz + 1) + ((corner(ix + 1, iy, iz + 1) - corner(ix, iy, iz + 1)) * ux);
        const double x11 =
            corner(ix, iy + 1, iz + 1) + ((corner(ix + 1, iy + 1, iz + 1) - corner(ix, iy + 1, iz + 1)) * ux);
        const double y0 = x00 + ((x10 - x00) * uy);
        const double y1 = x01 + ((x11 - x01) * uy);
        return y0 + ((y1 - y0) * uz);
    }
}

}
