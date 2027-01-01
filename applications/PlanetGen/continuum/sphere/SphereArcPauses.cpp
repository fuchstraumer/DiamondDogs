#include "SphereArcPauses.hpp"
#include "SphereConstants.hpp"
#include "SphereNoise.hpp"
#include <cmath>
#include <numbers>

namespace continuum::sphere
{

namespace
{
    // Share of full flare-up for a sum of waves, in standard deviations
    [[nodiscard]] math::Batch<double, math::k_DoubleLanes> FlareAt(math::Batch<double, math::k_DoubleLanes> deviations) noexcept;
    [[nodiscard]] double MeanFlare() noexcept;
}

ArcPauses MakeArcPauses(double radius_km, double strength, uint32_t seed) noexcept
{
    ArcPauses pauses{};
    pauses.Strength = strength;
    pauses.PerMean = 1.0 / MeanFlare();
    uint64_t random = MixSeed64((static_cast<uint64_t>(seed) << 32u) ^ 0x6172637061757365ull);
    // Along a line, such waves change their sign once per pi * sqrt(3) / (wave number) on average.
    const double wave = std::numbers::pi * std::numbers::sqrt3 * radius_km / k_ArcPauseKm;

    // scalar, SIMD exception (b): a few waves, each from the random numbers after the last one
    for (size_t i = 0u; i < pauses.Phase.size(); ++i)
    {
        const math::Double3 way = SeedDirection(random);
        pauses.WaveX[i] = wave * way.x;
        pauses.WaveY[i] = wave * way.y;
        pauses.WaveZ[i] = wave * way.z;
        pauses.Phase[i] = 2.0 * std::numbers::pi * SeedUniform(random);
    }

    return pauses;
}

math::Batch<double, math::k_DoubleLanes> ArcSupplyAt(const ArcPauses& pauses,
                                   math::Batch<double, math::k_DoubleLanes> x,
                                   math::Batch<double, math::k_DoubleLanes> y,
                                   math::Batch<double, math::k_DoubleLanes> z) noexcept
{
    using DoubleBatch = math::Batch<double, math::k_DoubleLanes>;
    DoubleBatch sum = DoubleBatch::Zero();

    for (size_t i = 0u; i < pauses.Phase.size(); ++i)
    {
        const DoubleBatch alongX = x.MultiplyAdd(DoubleBatch::Replicate(pauses.WaveX[i]), DoubleBatch::Replicate(pauses.Phase[i]));
        const DoubleBatch alongY = y.MultiplyAdd(DoubleBatch::Replicate(pauses.WaveY[i]), alongX);
        const DoubleBatch angle = z.MultiplyAdd(DoubleBatch::Replicate(pauses.WaveZ[i]), alongY);
        sum = sum + math::SinCos(angle).Cos;
    }

    const DoubleBatch one = DoubleBatch::Replicate(1.0);
    const DoubleBatch flare = FlareAt(sum * DoubleBatch::Replicate(std::sqrt(2.0 / k_ArcPauseWaves)));
    return flare.MultiplyAdd(DoubleBatch::Replicate(pauses.PerMean), -one).MultiplyAdd(DoubleBatch::Replicate(pauses.Strength), one);
}

namespace
{
    math::Batch<double, math::k_DoubleLanes> FlareAt(math::Batch<double, math::k_DoubleLanes> deviations) noexcept
    {
        using DoubleBatch = math::Batch<double, math::k_DoubleLanes>;
        const DoubleBatch share = (deviations - DoubleBatch::Replicate(k_ArcFlareOver - k_ArcPauseEdge))
            * DoubleBatch::Replicate(0.5 / k_ArcPauseEdge);
        const DoubleBatch inside = share.Max(DoubleBatch::Zero()).Min(DoubleBatch::Replicate(1.0));
        return inside * inside * (DoubleBatch::Replicate(3.0) - (inside + inside));
    }

    double MeanFlare() noexcept
    {
        using DoubleBatch = math::Batch<double, math::k_DoubleLanes>;
        constexpr int32_t k_Samples = 256;
        constexpr double k_Width = 10.0 / k_Samples;
        DoubleBatch sum = DoubleBatch::Zero();

        for (int32_t i = 0; i < k_Samples; i += math::k_DoubleLanes)
        {
            const DoubleBatch deviations = DoubleBatch::Ramp(i + 0.5).MultiplyAdd(DoubleBatch::Replicate(k_Width), DoubleBatch::Replicate(-5.0));
            sum = sum + (FlareAt(deviations) * math::Exp(DoubleBatch::Replicate(-0.5) * deviations * deviations));
        }

        return sum.HorizontalSum() * k_Width / std::sqrt(2.0 * std::numbers::pi);
    }
}

}
