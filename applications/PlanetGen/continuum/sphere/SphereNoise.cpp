#include "SphereNoise.hpp"
#include "SphereConstants.hpp"
#include <algorithm>
#include <cmath>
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
    double sum = 0.0;
    double norm = 0.0;
    double amp = 1.0;
    double freq = 1.0;

    for (int32_t o = 0; o < octaves; ++o)
    {
        sum +=
            amp * ValueNoise3D(p.x * freq, p.y * freq, p.z * freq, seed + (static_cast<uint32_t>(o) * 97u));
        norm += amp;
        amp *= k_NoiseGain;
        freq *= k_NoiseLacunarity;
    }

    return (norm > 0.0) ? (sum / norm) : 0.0;
}

// Swiss turbulence (Giliam de Carpentier, "Scape: 3. Procedural extensions", 2012), the rule in the noise
// library's NoiseRules.slang (Swiss, original warp, no falloff, hard clamp), on value noise with a
// central-difference gradient. Ridged octaves; each octave samples at a position moved along the accumulated
// gradient, and the running sum scales the amplitude, so crests branch and valleys stay smooth. Returns [-1,
// 1], crests high.
double SwissTurbulence3D(const Double3& p, uint32_t seed, int32_t octaves) noexcept
{
    constexpr double k_Gain = 0.5;
    constexpr double k_WarpStrength = 0.15;
    constexpr double k_Lacunarity = 2.0;
    constexpr double k_Step = 1e-3;

    double sum = 0.0;
    double range = 0.0;
    double amplitude = 1.0;
    double envelope = 1.0;
    Double3 warpSum{ 0.0, 0.0, 0.0 };
    Double3 offset{ 0.0, 0.0, 0.0 };

    for (int32_t o = 0; o < octaves; ++o)
    {
        const double freq = std::pow(k_Lacunarity, static_cast<double>(o));
        const Double3 q = p * freq + offset;
        const uint32_t s = seed + (static_cast<uint32_t>(o) * 97u);
        const auto noiseAt = [s](double x, double y, double z) noexcept
        {
            return (2.0 * ValueNoise3D(x, y, z, s)) - 1.0;
        };
        const double n = noiseAt(q.x, q.y, q.z);
        const Double3 grad
        {
            (noiseAt(q.x + k_Step, q.y, q.z) - noiseAt(q.x - k_Step, q.y, q.z)) / (2.0 * k_Step),
            (noiseAt(q.x, q.y + k_Step, q.z) - noiseAt(q.x, q.y - k_Step, q.z)) / (2.0 * k_Step),
            (noiseAt(q.x, q.y, q.z + k_Step) - noiseAt(q.x, q.y, q.z - k_Step)) / (2.0 * k_Step),
        };

        sum += amplitude * (1.0 - std::abs(n));
        range += envelope;
        warpSum = warpSum + grad * (amplitude * -n);
        offset = warpSum * (k_WarpStrength * freq * k_Lacunarity);
        amplitude *= k_Gain * std::clamp(sum, 0.0, 1.0);
        envelope *= k_Gain;
    }

    return (range > 0.0) ? ((2.0 * sum / range) - 1.0) : 0.0;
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
