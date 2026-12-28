#include "geo/Strata.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace
{
    using math::DoubleVector;
    using Doubles = math::Batch<double, math::k_DoubleLanes>;
    using Ints = Doubles::Index;

    constexpr double k_MinShortening = 0.05;
    constexpr double k_Rsqrt2 = 0.70710678118654752;
    constexpr double k_FaultHashScale = 1.0 / 16777216.0;

    // seeds for the noise channels: the seed plus a multiple of the golden ratio, then hashed
    constexpr uint32_t k_WarpXSalt = 0x9E3779B9u;
    constexpr uint32_t k_WarpYSalt = 0x3C6EF372u;
    constexpr uint32_t k_PlungeSalt = 0xDAA66D2Bu;
    constexpr uint32_t k_FaultSalt = 0x78DDE6E4u;
    constexpr uint32_t k_BendSeed = 0x2B7E1516u;
    constexpr double k_LongestBend_m = 60000.0;
    constexpr double k_BendShare = 0.3;

    constexpr std::array<std::array<double, 2>, 8> k_Gradients
    {{
        { 1.0, 0.0 }, { -1.0, 0.0 }, { 0.0, 1.0 }, { 0.0, -1.0 },
        { k_Rsqrt2, k_Rsqrt2 }, { -k_Rsqrt2, k_Rsqrt2 }, { k_Rsqrt2, -k_Rsqrt2 }, { -k_Rsqrt2, -k_Rsqrt2 },
    }};

    [[nodiscard]] uint32_t HashCell(int64_t x, int64_t y, uint32_t seed) noexcept;
    [[nodiscard]] double Fade(double t) noexcept;
    [[nodiscard]] double FadeDerivative(double t) noexcept;
    [[nodiscard]] const std::array<double, 2>& Gradient(int64_t x, int64_t y, uint32_t seed) noexcept;
    [[nodiscard]] uint32_t ChannelSeed(uint32_t seed, uint32_t salt) noexcept;
    [[nodiscard]] Doubles FuseAsScalar(Doubles a, Doubles b, Doubles c) noexcept;
    [[nodiscard]] Doubles Fade(Doubles t) noexcept;
    [[nodiscard]] Doubles CornerDot(Ints hash, Doubles offset_x, Doubles offset_y) noexcept;

    // The body of StrataNoisePath and StrataNoisePath4, which differ only in the type of a point.
    template <typename Coordinate>
    [[nodiscard]] Doubles NoiseAlongPath(std::span<const std::array<Coordinate, 2>> path,
                                         std::span<const double> weights,
                                         double scale,
                                         uint32_t seed) noexcept
    {
        const Doubles scales = Doubles::Replicate(scale);
        Doubles sum = Doubles::Zero();

        for (size_t i = 0u; i < path.size(); ++i)
        {
            const Doubles x = Doubles{ path[i][0] } * scales;
            const Doubles y = Doubles{ path[i][1] } * scales;
            sum = geo::StrataNoise(x, y, seed).MultiplyAdd(Doubles::Replicate(weights[i]), sum);
        }

        return sum;
    }

    [[nodiscard]] std::array<float, 4> ToFloat4(double x, double y, double z, double w) noexcept;
    [[nodiscard]] geo::StrataGpuLayer PackLayer(const geo::StrataLayer& layer) noexcept;
}

namespace geo
{
    uint32_t StrataHash(uint32_t value) noexcept
    {
        value ^= value >> 16u;
        value *= 0x7FEB352Du;
        value ^= value >> 15u;
        value *= 0x846CA68Bu;
        value ^= value >> 16u;
        return value;
    }

    Ints StrataHash(Ints value) noexcept
    {
        value = value ^ value.ShiftRightLogical(16);
        value = value * Ints::Replicate(0x7FEB352D);
        value = value ^ value.ShiftRightLogical(15);
        value = value * Ints::Replicate(static_cast<int32_t>(0x846CA68Bu));
        value = value ^ value.ShiftRightLogical(16);
        return value;
    }

    Doubles StrataNoise(Doubles x, Doubles y, uint32_t seed) noexcept
    {
        const Doubles cellX = x.Floor();
        const Doubles cellY = y.Floor();
        const Ints ix = cellX.ToInt();
        const Ints iy = cellY.ToInt();
        const Doubles fx = x - cellX;
        const Doubles fy = y - cellY;
        const Doubles one = Doubles::Replicate(1.0);
        const Doubles fromX = fx - one;
        const Doubles fromY = fy - one;

        // HashCell for the four corners of each cell
        const Ints next = Ints::Replicate(1);
        const Ints seedHash = Ints::Replicate(static_cast<int32_t>(StrataHash(seed)));
        const Ints hashY0 = StrataHash(iy ^ seedHash);
        const Ints hashY1 = StrataHash((iy + next) ^ seedHash);

        const Doubles n00 = CornerDot(StrataHash(ix ^ hashY0), fx, fy);
        const Doubles n10 = CornerDot(StrataHash((ix + next) ^ hashY0), fromX, fy);
        const Doubles n01 = CornerDot(StrataHash(ix ^ hashY1), fx, fromY);
        const Doubles n11 = CornerDot(StrataHash((ix + next) ^ hashY1), fromX, fromY);

        const Doubles sx = Fade(fx);
        const Doubles sy = Fade(fy);
        const Doubles bottom = FuseAsScalar(sx, n10 - n00, n00);
        const Doubles top = FuseAsScalar(sx, n11 - n01, n01);
        return Doubles::Replicate(std::numbers::sqrt2) * FuseAsScalar(sy, top - bottom, bottom);
    }

    Doubles StrataNoisePath(std::span<const std::array<Doubles, 2>> path,
                            std::span<const double> weights,
                            double scale,
                            uint32_t seed) noexcept
    {
        return NoiseAlongPath(path, weights, scale, seed);
    }

    DoubleVector StrataNoise4(DoubleVector x, DoubleVector y, uint32_t seed) noexcept
    {
        return StrataNoise(Doubles{ x }, Doubles{ y }, seed).ToVector();
    }

    DoubleVector StrataNoisePath4(std::span<const std::array<DoubleVector, 2>> path,
                                  std::span<const double> weights,
                                  double scale,
                                  uint32_t seed) noexcept
    {
        return NoiseAlongPath(path, weights, scale, seed).ToVector();
    }

    double StrataNoise(double x, double y, uint32_t seed) noexcept
    {
        return StrataNoiseGradient(x, y, seed)[0];
    }

    std::array<double, 3> StrataNoiseGradient(double x, double y, uint32_t seed) noexcept
    {
        const double cellX = std::floor(x);
        const double cellY = std::floor(y);
        const int64_t ix = static_cast<int64_t>(cellX);
        const int64_t iy = static_cast<int64_t>(cellY);
        const double fx = x - cellX;
        const double fy = y - cellY;

        const std::array<double, 2>& g00 = Gradient(ix, iy, seed);
        const std::array<double, 2>& g10 = Gradient(ix + 1, iy, seed);
        const std::array<double, 2>& g01 = Gradient(ix, iy + 1, seed);
        const std::array<double, 2>& g11 = Gradient(ix + 1, iy + 1, seed);
        const double n00 = (g00[0] * fx) + (g00[1] * fy);
        const double n10 = (g10[0] * (fx - 1.0)) + (g10[1] * fy);
        const double n01 = (g01[0] * fx) + (g01[1] * (fy - 1.0));
        const double n11 = (g11[0] * (fx - 1.0)) + (g11[1] * (fy - 1.0));

        const double sx = Fade(fx);
        const double sy = Fade(fy);
        const double bottom = n00 + (sx * (n10 - n00));
        const double top = n01 + (sx * (n11 - n01));

        // the derivatives of bottom and top, then of the blend between them
        const double dsx = FadeDerivative(fx);
        const double dsy = FadeDerivative(fy);
        const double bottomX = g00[0] + (sx * (g10[0] - g00[0])) + (dsx * (n10 - n00));
        const double bottomY = g00[1] + (sx * (g10[1] - g00[1]));
        const double topX = g01[0] + (sx * (g11[0] - g01[0])) + (dsx * (n11 - n01));
        const double topY = g01[1] + (sx * (g11[1] - g01[1]));

        return
        {
            std::numbers::sqrt2 * (bottom + (sy * (top - bottom))),
            std::numbers::sqrt2 * (bottomX + (sy * (topX - bottomX))),
            std::numbers::sqrt2 * (bottomY + (sy * (topY - bottomY)) + (dsy * (top - bottom))),
        };
    }

    StrataSample EvaluateStrata(const StrataParams& params, const StrataStack& stack, std::array<double, 2> u, double z) noexcept
    {
        // the warp, and its Jacobian: row r of jacobian is d warped[r] / du
        std::array<double, 2> warped = u;
        std::array<std::array<double, 2>, 2> jacobian{ { { 1.0, 0.0 }, { 0.0, 1.0 } } };

        if (params.WarpAmplitude_m > 0.0 && params.WarpWavelength_m > 0.0)
        {
            const double wx = u[0] / params.WarpWavelength_m;
            const double wy = u[1] / params.WarpWavelength_m;
            const std::array<double, 3> noiseX = StrataNoiseGradient(wx, wy, ChannelSeed(params.Seed, k_WarpXSalt));
            const std::array<double, 3> noiseY = StrataNoiseGradient(wx, wy, ChannelSeed(params.Seed, k_WarpYSalt));
            const double scale = params.WarpAmplitude_m / params.WarpWavelength_m;
            warped[0] += params.WarpAmplitude_m * noiseX[0];
            warped[1] += params.WarpAmplitude_m * noiseY[0];
            jacobian[0] = { 1.0 + (scale * noiseX[1]), scale * noiseX[2] };
            jacobian[1] = { scale * noiseY[1], 1.0 + (scale * noiseY[2]) };
        }

        // the folds: a wave across the axis whose steepest limb dips at acos(shortening)
        const double across = (warped[1] * params.FoldAxis[0]) - (warped[0] * params.FoldAxis[1]);
        const double waveNumber = 2.0 * std::numbers::pi / params.Wavelength_m;
        const double limbDip = std::acos(std::clamp(params.Shortening, k_MinShortening, 1.0));
        const double slopePerAmplitude = waveNumber * ((1.0 - params.Sharpness) + (params.Sharpness * 2.0 / std::numbers::pi));
        const double baseAmplitude = std::tan(limbDip) / slopePerAmplitude;
        double amplitude = baseAmplitude;
        // d(amplitude) / d(warped)
        std::array<double, 2> amplitudeGradient{ 0.0, 0.0 };

        if (params.PlungeVariation > 0.0 && params.PlungeWavelength_m > 0.0)
        {
            const std::array<double, 3> plunge = StrataNoiseGradient(warped[0] / params.PlungeWavelength_m, warped[1] / params.PlungeWavelength_m, ChannelSeed(params.Seed, k_PlungeSalt));
            amplitude *= 1.0 - (params.PlungeVariation * (0.5 - (0.5 * plunge[0])));
            const double scale = baseAmplitude * params.PlungeVariation * 0.5 / params.PlungeWavelength_m;
            amplitudeGradient = { scale * plunge[1], scale * plunge[2] };
        }

        const double angle = (waveNumber * across) + params.Phase_rad;
        const double sine = std::sin(angle);
        const double cosine = std::cos(angle);
        const double chevron = (2.0 / std::numbers::pi) * std::asin(sine);
        const double wave = ((1.0 - params.Sharpness) * sine) + (params.Sharpness * chevron);
        const double fold = amplitude * wave;

        // the datum slope: d(fold) / d(warped), then through J to d / du, plus the dip. A chevron hinge has no slope,
        // so it takes 0 there
        const double chevronSlope = (cosine == 0.0) ? 0.0 : std::copysign(2.0 / std::numbers::pi, cosine);
        const double waveSlope = waveNumber * (((1.0 - params.Sharpness) * cosine) + (params.Sharpness * chevronSlope));
        const std::array<double, 2> foldByWarped
        {
            (amplitude * waveSlope * -params.FoldAxis[1]) + (wave * amplitudeGradient[0]),
            (amplitude * waveSlope * params.FoldAxis[0]) + (wave * amplitudeGradient[1]),
        };
        const double slopeX = params.Dip[0] + (foldByWarped[0] * jacobian[0][0]) + (foldByWarped[1] * jacobian[1][0]);
        const double slopeY = params.Dip[1] + (foldByWarped[0] * jacobian[0][1]) + (foldByWarped[1] * jacobian[1][1]);

        // the faults: blocks between parallel vertical planes, each moved up or down by its own throw
        double throw_m = 0.0;
        double faultDistance = std::numeric_limits<double>::infinity();

        if (params.FaultSpacing_m > 0.0)
        {
            const double blocks = ((warped[0] * params.FaultNormal[0]) + (warped[1] * params.FaultNormal[1])) / params.FaultSpacing_m;
            const double block = std::floor(blocks);
            const uint32_t hash = HashCell(static_cast<int64_t>(block), 0, ChannelSeed(params.Seed, k_FaultSalt));
            const double unit = static_cast<double>(hash >> 8u) * k_FaultHashScale;
            throw_m = params.FaultThrow_m * ((2.0 * unit) - 1.0);
            const double within = blocks - block;
            faultDistance = std::min(within, 1.0 - within) * params.FaultSpacing_m;
        }

        StrataSample sample{};
        sample.DatumElevation_m = params.Datum_m + (params.Dip[0] * u[0]) + (params.Dip[1] * u[1]) + fold + throw_m;
        sample.Depth_m = sample.DatumElevation_m - z;
        sample.FaultDistance_m = faultDistance;

        // the bedding plane is a level set of the depth; its upward normal is (-slope, 1), normalized
        const double length = std::sqrt((slopeX * slopeX) + (slopeY * slopeY) + 1.0);
        sample.BeddingNormal = { -slopeX / length, -slopeY / length, 1.0 / length };

        if (stack.HasBasement && sample.Depth_m >= stack.BasementDepth_m)
        {
            sample.Layer = stack.LayerCount;
            sample.ContactDistance_m = sample.Depth_m - stack.BasementDepth_m;
            return sample;
        }

        double period = 0.0;

        for (uint32_t layer = 0u; layer < stack.LayerCount; ++layer)
        {
            period += stack.Layers[layer].Thickness_m;
        }

        const double inPeriod = sample.Depth_m - (period * std::floor(sample.Depth_m / period));
        double top = 0.0;
        sample.Layer = stack.LayerCount - 1u;
        sample.ContactDistance_m = 0.0;

        for (uint32_t layer = 0u; layer < stack.LayerCount; ++layer)
        {
            const double bottom = top + stack.Layers[layer].Thickness_m;

            if (inPeriod < bottom)
            {
                sample.Layer = layer;
                sample.ContactDistance_m = std::min(inPeriod - top, bottom - inPeriod);
                break;
            }

            top = bottom;
        }

        if (stack.HasBasement)
        {
            sample.ContactDistance_m = std::min(sample.ContactDistance_m, stack.BasementDepth_m - sample.Depth_m);
        }

        return sample;
    }

    const StrataLayer& StrataLayerAt(const StrataStack& stack, uint32_t layer) noexcept
    {
        return (layer >= stack.LayerCount) ? stack.Basement : stack.Layers[layer];
    }

    StrataGpuModel PackStrataGpu(const StrataParams& params, const StrataStack& stack) noexcept
    {
        StrataGpuModel model{};
        model.AxisDip = ToFloat4(params.FoldAxis[0], params.FoldAxis[1], params.Dip[0], params.Dip[1]);
        model.Fold = ToFloat4(params.Datum_m, params.Shortening, params.Wavelength_m, params.Sharpness);
        model.Warp = ToFloat4(params.Phase_rad, params.WarpAmplitude_m, params.WarpWavelength_m, params.PlungeVariation);
        model.Faults = ToFloat4(params.FaultNormal[0], params.FaultNormal[1], params.FaultSpacing_m, params.FaultThrow_m);
        model.Plunge = ToFloat4(params.PlungeWavelength_m, stack.BasementDepth_m, 0.0, 0.0);
        model.Counts = { params.Seed, stack.LayerCount, stack.HasBasement ? 1u : 0u, stack.Bands.IsPresent ? 1u : 0u };
        model.Bands = ToFloat4(stack.Bands.Threshold, 0.0, 0.0, params.FaultSoftness);

        for (uint32_t layer = 0u; layer < stack.LayerCount; ++layer)
        {
            model.Layers[layer] = PackLayer(stack.Layers[layer]);
        }

        model.Layers[stack.LayerCount] = PackLayer(stack.Basement);

        if (stack.Bands.IsPresent)
        {
            model.Layers[stack.LayerCount + 1u] = PackLayer(stack.Bands.Rock);
        }

        return model;
    }

    std::array<double, 2> BendStrataEdge(std::array<double, 2> u, double coarsest_m, double finest_m) noexcept
    {
        std::array<double, 2> bent = u;
        uint32_t octave = 0u;

        for (double wave_m = k_LongestBend_m; wave_m > std::max(finest_m, 1.0); wave_m *= 0.5)
        {
            if (wave_m <= coarsest_m)
            {
                const double x = u[0] / wave_m;
                const double y = u[1] / wave_m;
                bent[0] += k_BendShare * wave_m * StrataNoise(x, y, k_BendSeed + (2u * octave));
                bent[1] += k_BendShare * wave_m * StrataNoise(x, y, k_BendSeed + (2u * octave) + 1u);
            }

            ++octave;
        }

        return bent;
    }

    std::array<Doubles, 2> BendStrataEdge(const std::array<Doubles, 2>& u, double coarsest_m, double finest_m) noexcept
    {
        std::array<Doubles, 2> bent = u;
        uint32_t octave = 0u;

        for (double wave_m = k_LongestBend_m; wave_m > std::max(finest_m, 1.0); wave_m *= 0.5)
        {
            if (wave_m <= coarsest_m)
            {
                const Doubles wave = Doubles::Replicate(wave_m);
                const Doubles share = Doubles::Replicate(k_BendShare * wave_m);
                const Doubles x = u[0] / wave;
                const Doubles y = u[1] / wave;
                bent[0] = FuseAsScalar(share, StrataNoise(x, y, k_BendSeed + (2u * octave)), bent[0]);
                bent[1] = FuseAsScalar(share, StrataNoise(x, y, k_BendSeed + (2u * octave) + 1u), bent[1]);
            }

            ++octave;
        }

        return bent;
    }

    std::array<DoubleVector, 2> BendStrataEdge4(const std::array<DoubleVector, 2>& u,
                                                double coarsest_m,
                                                double finest_m) noexcept
    {
        const std::array<Doubles, 2> bent = BendStrataEdge({ Doubles{ u[0] }, Doubles{ u[1] } }, coarsest_m, finest_m);
        return { bent[0].ToVector(), bent[1].ToVector() };
    }
}

namespace
{
    uint32_t HashCell(int64_t x, int64_t y, uint32_t seed) noexcept
    {
        // the GPU wraps cell indices to 32 bits; so does the cast
        const uint32_t hashY = geo::StrataHash(static_cast<uint32_t>(y) ^ geo::StrataHash(seed));
        return geo::StrataHash(static_cast<uint32_t>(x) ^ hashY);
    }

    double Fade(double t) noexcept
    {
        return t * t * t * ((t * ((t * 6.0) - 15.0)) + 10.0);
    }

    double FadeDerivative(double t) noexcept
    {
        const double fromOne = t - 1.0;
        return 30.0 * t * t * fromOne * fromOne;
    }

    const std::array<double, 2>& Gradient(int64_t x, int64_t y, uint32_t seed) noexcept
    {
        return k_Gradients[HashCell(x, y, seed) & 7u];
    }

    uint32_t ChannelSeed(uint32_t seed, uint32_t salt) noexcept
    {
        return geo::StrataHash(seed + salt);
    }

    Doubles FuseAsScalar(Doubles a, Doubles b, Doubles c) noexcept
    {
        // clang fuses the a * b + c of the scalar code and cl does not; the lanes must do the same
    #if defined(__clang__)
        return a.MultiplyAdd(b, c);
    #else
        return (a * b) + c;
    #endif
    }

    Doubles Fade(Doubles t) noexcept
    {
        const Doubles inner = FuseAsScalar(t, Doubles::Replicate(6.0), Doubles::Replicate(-15.0));
        return t * t * t * FuseAsScalar(t, inner, Doubles::Replicate(10.0));
    }

    Doubles CornerDot(Ints hash, Doubles offset_x, Doubles offset_y) noexcept
    {
        // k_Gradients is 16 doubles in pairs
        const Ints pair = (hash & Ints::Replicate(7)).ShiftLeft(1);
        const Doubles gradientX = Doubles::Gather(k_Gradients[0].data(), pair);
        const Doubles gradientY = Doubles::Gather(k_Gradients[0].data() + 1, pair);
        return FuseAsScalar(gradientX, offset_x, gradientY * offset_y);
    }

    std::array<float, 4> ToFloat4(double x, double y, double z, double w) noexcept
    {
        return { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), static_cast<float>(w) };
    }

    geo::StrataGpuLayer PackLayer(const geo::StrataLayer& layer) noexcept
    {
        return geo::StrataGpuLayer
        {
            .Rock = ToFloat4(layer.Thickness_m, layer.Erodibility, layer.TalusAngle_deg, layer.Diffusivity),
            .Color = { layer.Color[0], layer.Color[1], layer.Color[2], static_cast<float>(layer.ScreeAngle_deg) },
            .Info = { static_cast<uint32_t>(layer.Family), 0u, 0u, 0u },
            .Beds = ToFloat4(layer.BedThickness_m, layer.BedContrast, 0.0, 0.0),
        };
    }
}
