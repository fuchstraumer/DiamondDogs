#include "StartPreviewMap.hpp"
#include "SphereConstants.hpp"
#include "SphereContinents.hpp"
#include "SphereMesh.hpp"
#include "SphereOptions.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <numbers>
#include <ratio>
#include <span>
#include <string>
#include <vector>

namespace planet::start_editor
{
namespace
{
    using math::FloatVector8;
    using math::Int32x8;
    using math::IntVector8;
    using math::VectorMask8;

    struct Rgb8Vec
    {
        FloatVector8 R;
        FloatVector8 G;
        FloatVector8 B;
    };

    Rgb8Vec SolidRgb(float r, float g, float b) noexcept;
    FloatVector8 Clamp01(FloatVector8 value) noexcept;
    Rgb8Vec LerpRgb(const Rgb8Vec& a, const Rgb8Vec& b, FloatVector8 t) noexcept;
    Rgb8Vec SelectRgb(VectorMask8 mask, const Rgb8Vec& when_clear, const Rgb8Vec& when_set) noexcept;
    IntVector8 PackRgba8(const Rgb8Vec& color) noexcept;
    Rgb8Vec FloodedShelfRgb(FloatVector8 rel_elev_km) noexcept;
    Rgb8Vec DryCrustRgb(FloatVector8 rel_elev_km) noexcept;
    IntVector8 ColorizeCrust8(FloatVector8 thick_km, FloatVector8 rel_elev_km, VectorMask8 is_coast) noexcept;
    IntVector8 ColorizeStiffness8(FloatVector8 thick_km,
                                  FloatVector8 rel_elev_km,
                                  FloatVector8 trait,
                                  VectorMask8 is_coast) noexcept;
    IntVector8 ColorizeCombined8(FloatVector8 thick_km,
                                 FloatVector8 rel_elev_km,
                                 FloatVector8 trait,
                                 VectorMask8 is_coast) noexcept;
    IntVector8 ColorizeCratonBlocks8(FloatVector8 thick_km,
                                     FloatVector8 rel_elev_km,
                                     IntVector8 craton_id,
                                     FloatVector8 trait,
                                     VectorMask8 is_coast) noexcept;
    bool Differs(double a, double b) noexcept;
}

void StartPreviewMap::EnsureOrder(uint32_t target_order, double radius_km)
{
    if (this->order == target_order && std::abs(this->radiusKm - radius_km) < 1.0e-6 && !pixelToCell.empty())
    {
        return;
    }

    this->order = target_order;
    this->radiusKm = radius_km;
    mesh = continuum::sphere::BuildSphereMesh(target_order, radius_km);
    const size_t cellCount = static_cast<size_t>(mesh.CellCount);
    const float initSeaFloorKm = static_cast<float>(continuum::sphere::k_RidgeElevationKm
        - (continuum::sphere::k_SeaFloorSinkKmPerRootMy * std::sqrt(continuum::sphere::k_InitialSeaFloorAgeMy)));
    initOceanElevKm.assign(cellCount, initSeaFloorKm);
    isCoast.assign(cellCount, 0u);
    cellRgba.assign(cellCount, 0);

    const size_t edgeCount = static_cast<size_t>(mesh.EdgeCount);
    edgeCellA.resize(edgeCount);
    edgeCellB.resize(edgeCount);
    edgeLenKm.resize(edgeCount);

    for (size_t e = 0u; e < edgeCount; ++e)
    {
        edgeCellA[e] = static_cast<int32_t>(mesh.EdgeCells[e * 2u]);
        edgeCellB[e] = static_cast<int32_t>(mesh.EdgeCells[(e * 2u) + 1u]);
        edgeLenKm[e] = mesh.EdgeNormalLen[(e * 4u) + 3u];
    }

    const size_t pixelCount = static_cast<size_t>(k_PreviewWidth) * static_cast<size_t>(k_PreviewHeight);
    pixelToCell.resize(pixelCount);

    const double invW = 1.0 / static_cast<double>(k_PreviewWidth);
    const double invH = 1.0 / static_cast<double>(k_PreviewHeight);

    for (int32_t y = 0; y < k_PreviewHeight; ++y)
    {
        const double v = (static_cast<double>(y) + 0.5) * invH;
        const double lat = (0.5 - v) * std::numbers::pi;
        const double cosLat = std::cos(lat);
        const double sinLat = std::sin(lat);
        const size_t rowOffset = static_cast<size_t>(y) * static_cast<size_t>(k_PreviewWidth);

        for (int32_t x = 0; x < k_PreviewWidth; ++x)
        {
            const double u = (static_cast<double>(x) + 0.5) * invW;
            const double lon = (u - 0.5) * (2.0 * std::numbers::pi);
            const math::Double3 dir{ cosLat * std::cos(lon), cosLat * std::sin(lon), sinLat };
            const uint64_t nested = geo::HealpixNestedIndex(dir, target_order);
            pixelToCell[rowOffset + static_cast<size_t>(x)] = static_cast<int32_t>(nested);
        }
    }
}

void StartPreviewMap::RebuildStart(const continuum::sphere::RunOptions& options)
{
    const auto tStart = std::chrono::steady_clock::now();
    EnsureOrder(options.Order, options.World.RadiusKm);

    metrics = continuum::sphere::SeedNoiseContinentsPreview(mesh,
                                                            options.Seed,
                                                            options.LandFraction,
                                                            options.World.CrustThicknessKm,
                                                            options.TerraneCount,
                                                            options.ContinentShape,
                                                            options.TraitField,
                                                            scene,
                                                            cratonIds);

    continuum::sphere::ComputeElevationField(scene.T0,
                                             initOceanElevKm,
                                             {},
                                             {},
                                             {},
                                             options.World.CrustBuoyancy,
                                             elevKm);
    UpdateSeaLevel(options.World.WaterVolumeKm3);

    const auto tEnd = std::chrono::steady_clock::now();
    lastBuildMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();
}

void StartPreviewMap::UpdateSeaLevel(double target_water_vol_km3) noexcept
{
    if (elevKm.empty() || mesh.CellCount <= 0)
    {
        return;
    }

    seaLevelKm = continuum::sphere::SolveSeaLevelForWaterVolume(elevKm, mesh.CellAreaKm2, target_water_vol_km3);

    const int32_t cellCount = static_cast<int32_t>(elevKm.size());
    const float seaLevelF = static_cast<float>(seaLevelKm);
    const float epsF = static_cast<float>(continuum::sphere::k_EpsKm);
    const FloatVector8 seaVec = FloatVector8::Replicate(seaLevelF);
    const FloatVector8 epsVec = FloatVector8::Replicate(epsF);

    int32_t dryCount = 0;
    int32_t shelfCount = 0;
    int32_t i = 0;

    for (; i + 8 <= cellCount; i += 8)
    {
        const FloatVector8 elev = FloatVector8::Load(elevKm.data() + i);
        const FloatVector8 thick = FloatVector8::Load(scene.T0.data() + i);
        const VectorMask8 dryMask = elev.CompareGreaterOrEqual(seaVec);
        const VectorMask8 shelfMask = (~dryMask) & thick.CompareGreater(epsVec);
        dryCount += std::popcount(dryMask.LaneBits());
        shelfCount += std::popcount(shelfMask.LaneBits());
    }

    for (; i < cellCount; ++i)
    {
        if (elevKm[static_cast<size_t>(i)] >= seaLevelF)
        {
            ++dryCount;
        }
        else if (scene.T0[static_cast<size_t>(i)] > epsF)
        {
            ++shelfCount;
        }
    }

    std::ranges::fill(isCoast, uint8_t{ 0u });
    const int32_t edgeCount = static_cast<int32_t>(edgeCellA.size());
    const FloatVector8 zeroVec = FloatVector8::Zero();
    FloatVector8 coastLenAcc = FloatVector8::Zero();
    int32_t e = 0;

    for (; e + 8 <= edgeCount; e += 8)
    {
        const IntVector8 idxA = IntVector8::Load(edgeCellA.data() + e);
        const IntVector8 idxB = IntVector8::Load(edgeCellB.data() + e);
        const FloatVector8 elevA = FloatVector8::Gather(elevKm.data(), idxA);
        const FloatVector8 elevB = FloatVector8::Gather(elevKm.data(), idxB);
        const VectorMask8 dryA = elevA.CompareGreaterOrEqual(seaVec);
        const VectorMask8 dryB = elevB.CompareGreaterOrEqual(seaVec);
        const VectorMask8 cross = (dryA & ~dryB) | (~dryA & dryB);
        const uint32_t crossBits = cross.LaneBits();

        if (crossBits != 0u)
        {
            const FloatVector8 len = FloatVector8::Load(edgeLenKm.data() + e);
            coastLenAcc = coastLenAcc + math::Select(cross, zeroVec, len);
            const uint32_t dryABits = dryA.LaneBits();
            uint32_t remaining = crossBits;

            while (remaining != 0u)
            {
                const int32_t lane = std::countr_zero(remaining);
                remaining &= remaining - 1u;
                const bool aIsDry = ((dryABits >> static_cast<uint32_t>(lane)) & 1u) != 0u;
                const size_t edgeIdx = static_cast<size_t>(e + lane);
                const int32_t dryCell = aIsDry ? edgeCellA[edgeIdx] : edgeCellB[edgeIdx];
                isCoast[static_cast<size_t>(dryCell)] = 1u;
            }
        }
    }

    double coastLenKm = static_cast<double>(coastLenAcc.HorizontalSum());

    for (; e < edgeCount; ++e)
    {
        const size_t eIdx = static_cast<size_t>(e);
        const int32_t a = edgeCellA[eIdx];
        const int32_t b = edgeCellB[eIdx];
        const bool dryA = elevKm[static_cast<size_t>(a)] >= seaLevelF;
        const bool dryB = elevKm[static_cast<size_t>(b)] >= seaLevelF;

        if (dryA != dryB)
        {
            coastLenKm += static_cast<double>(edgeLenKm[eIdx]);
            isCoast[static_cast<size_t>(dryA ? a : b)] = 1u;
        }
    }

    const double dryAreaKm2 = static_cast<double>(dryCount) * mesh.CellAreaKm2;
    dryLandFraction = static_cast<double>(dryCount) / static_cast<double>(cellCount);
    floodedShelfFraction = static_cast<double>(shelfCount) / static_cast<double>(cellCount);
    dryCoastRoughness = (dryAreaKm2 > 0.0) ? (coastLenKm / std::sqrt(dryAreaKm2)) : 0.0;
}

void StartPreviewMap::RenderToRgba(PreviewLayer layer, std::span<uint8_t> out_rgba)
{
    const size_t pixelCount = static_cast<size_t>(k_PreviewWidth) * static_cast<size_t>(k_PreviewHeight);

    if (out_rgba.size() < pixelCount * 4u
        || scene.T0.empty()
        || elevKm.size() != scene.T0.size()
        || pixelToCell.size() != pixelCount)
    {
        return;
    }

    const int32_t cellCount = static_cast<int32_t>(scene.T0.size());
    const FloatVector8 seaVec = FloatVector8::Replicate(static_cast<float>(seaLevelKm));
    const FloatVector8 epsVec = FloatVector8::Replicate(static_cast<float>(continuum::sphere::k_EpsKm));
    const FloatVector8 zeroVec = FloatVector8::Zero();
    const FloatVector8 negOneVec = FloatVector8::Replicate(-1.0f);
    const FloatVector8 posOneVec = FloatVector8::Replicate(1.0f);

    // Colorize per-cell (12k at o5 / 49k at o6) in 8-wide SIMD, then gather-blit 524k pixels.
    for (int32_t i = 0; i + 8 <= cellCount; i += 8)
    {
        const FloatVector8 thick = FloatVector8::Load(scene.T0.data() + i);
        const FloatVector8 elev = FloatVector8::Load(elevKm.data() + i);
        const FloatVector8 relElev = elev - seaVec;
        const VectorMask8 hasCrust = thick.CompareGreater(epsVec);
        const FloatVector8 safeThick = math::Select(hasCrust, posOneVec, thick);
        const FloatVector8 rawTrait = FloatVector8::Load(scene.Trait0.data() + i) / safeThick;
        const FloatVector8 clampedTrait = rawTrait.Max(negOneVec).Min(posOneVec);
        const FloatVector8 trait = math::Select(hasCrust, zeroVec, clampedTrait);
        const VectorMask8 coastMask = VectorMask8::LoadBytes(isCoast.data() + i);

        IntVector8 packed = IntVector8::Zero();

        switch (layer)
        {
        case PreviewLayer::CrustThickness:
            packed = ColorizeCrust8(thick, relElev, coastMask);
            break;
        case PreviewLayer::Stiffness:
            packed = ColorizeStiffness8(thick, relElev, trait, coastMask);
            break;
        case PreviewLayer::CratonBlocks:
            packed = ColorizeCratonBlocks8(thick,
                                           relElev,
                                           IntVector8::Load(cratonIds.data() + i),
                                           trait,
                                           coastMask);
            break;
        case PreviewLayer::Combined:
        default:
            packed = ColorizeCombined8(thick, relElev, trait, coastMask);
            break;
        }

        packed.Store(cellRgba.data() + i);
    }

    const int32_t totalPixels = static_cast<int32_t>(pixelCount);
    uint8_t* dstBytes = out_rgba.data();

    for (int32_t p = 0; p < totalPixels; p += 8)
    {
        const IntVector8 cellIdx = IntVector8::Load(pixelToCell.data() + p);
        const IntVector8 packed = IntVector8::Gather(cellRgba.data(), cellIdx);
        Int32x8 block{};
        packed.Store(block);
        std::memcpy(dstBytes + (static_cast<size_t>(p) * 4u), block.values.data(), 32u);
    }
}

const continuum::sphere::StartPreviewMetrics& StartPreviewMap::Metrics() const noexcept
{
    return metrics;
}

double StartPreviewMap::DryLandFraction() const noexcept
{
    return dryLandFraction;
}

double StartPreviewMap::FloodedShelfFraction() const noexcept
{
    return floodedShelfFraction;
}

double StartPreviewMap::DryCoastRoughness() const noexcept
{
    return dryCoastRoughness;
}

double StartPreviewMap::SeaLevelKm() const noexcept
{
    return seaLevelKm;
}

double StartPreviewMap::LastBuildMs() const noexcept
{
    return lastBuildMs;
}

uint32_t StartPreviewMap::CurrentOrder() const noexcept
{
    return order;
}

std::string BuildCliFlags(const continuum::sphere::RunOptions& options)
{
    const continuum::sphere::RunOptions def = continuum::sphere::DefaultRunOptions();
    std::string flags = std::format("--seed={} --land-fraction={:.3f}", options.Seed, options.LandFraction);

    if (Differs(options.World.WaterEarthOceans, def.World.WaterEarthOceans))
    {
        flags += std::format(" --water-oceans={:.2f}", options.World.WaterEarthOceans);
    }

    if (options.TerraneCount != def.TerraneCount)
    {
        flags += std::format(" --terrane-count={}", options.TerraneCount);
    }

    if (Differs(options.TraitLog2Span, def.TraitLog2Span))
    {
        flags += std::format(" --trait-span={:.2f}", options.TraitLog2Span);
    }

    const continuum::sphere::ContinentShapeSpec& s = options.ContinentShape;
    const continuum::sphere::ContinentShapeSpec& ds = def.ContinentShape;

    if (Differs(s.MacroFreq, ds.MacroFreq))
    {
        flags += std::format(" --start-macro-freq={:.2f}", s.MacroFreq);
    }

    if (Differs(s.WarpAmp, ds.WarpAmp))
    {
        flags += std::format(" --start-warp-amp={:.2f}", s.WarpAmp);
    }

    if (Differs(s.WarpFreq, ds.WarpFreq))
    {
        flags += std::format(" --start-warp-freq={:.2f}", s.WarpFreq);
    }

    if (Differs(s.MacroWeight, ds.MacroWeight))
    {
        flags += std::format(" --start-macro-weight={:.2f}", s.MacroWeight);
    }

    if (Differs(s.DetailFreq, ds.DetailFreq))
    {
        flags += std::format(" --start-detail-freq={:.2f}", s.DetailFreq);
    }

    if (Differs(s.NoiseGain, ds.NoiseGain))
    {
        flags += std::format(" --start-noise-gain={:.2f}", s.NoiseGain);
    }

    if (Differs(s.CoastRampKm, ds.CoastRampKm))
    {
        flags += std::format(" --start-coast-ramp-km={:.1f}", s.CoastRampKm);
    }

    if (Differs(s.CratonThickSpreadKm, ds.CratonThickSpreadKm))
    {
        flags += std::format(" --start-thick-spread-km={:.2f}", s.CratonThickSpreadKm);
    }

    if (Differs(s.CratonOutlineMix, ds.CratonOutlineMix))
    {
        flags += std::format(" --start-craton-outline={:.2f}", s.CratonOutlineMix);
    }

    const continuum::sphere::TraitFieldSpec& t = options.TraitField;
    const continuum::sphere::TraitFieldSpec& dt = def.TraitField;

    if (t.VoronoiCount != dt.VoronoiCount)
    {
        flags += std::format(" --voronoi-cratons={}", t.VoronoiCount);
    }

    if (Differs(t.VoronoiBeltKm, dt.VoronoiBeltKm))
    {
        flags += std::format(" --voronoi-belt-km={:.1f}", t.VoronoiBeltKm);
    }

    if (Differs(t.VoronoiBeltShare, dt.VoronoiBeltShare))
    {
        flags += std::format(" --voronoi-belt-share={:.2f}", t.VoronoiBeltShare);
    }

    if (Differs(t.VoronoiBeltSpread, dt.VoronoiBeltSpread))
    {
        flags += std::format(" --voronoi-belt-spread={:.2f}", t.VoronoiBeltSpread);
    }

    if (Differs(t.VoronoiMobileShare, dt.VoronoiMobileShare))
    {
        flags += std::format(" --voronoi-mobile-share={:.2f}", t.VoronoiMobileShare);
    }

    if (Differs(t.BeltTrait, dt.BeltTrait))
    {
        flags += std::format(" --voronoi-belt-trait={:.2f}", t.BeltTrait);
    }

    return flags;
}

namespace
{
    Rgb8Vec SolidRgb(float r, float g, float b) noexcept
    {
        return Rgb8Vec
        {
            FloatVector8::Replicate(r),
            FloatVector8::Replicate(g),
            FloatVector8::Replicate(b),
        };
    }

    FloatVector8 Clamp01(FloatVector8 value) noexcept
    {
        return value.Max(FloatVector8::Zero()).Min(FloatVector8::Replicate(1.0f));
    }

    Rgb8Vec LerpRgb(const Rgb8Vec& a, const Rgb8Vec& b, FloatVector8 t) noexcept
    {
        const FloatVector8 u = Clamp01(t);
        return Rgb8Vec
        {
            math::Lerp(a.R, b.R, u),
            math::Lerp(a.G, b.G, u),
            math::Lerp(a.B, b.B, u),
        };
    }

    Rgb8Vec SelectRgb(VectorMask8 mask, const Rgb8Vec& when_clear, const Rgb8Vec& when_set) noexcept
    {
        return Rgb8Vec
        {
            math::Select(mask, when_clear.R, when_set.R),
            math::Select(mask, when_clear.G, when_set.G),
            math::Select(mask, when_clear.B, when_set.B),
        };
    }

    IntVector8 PackRgba8(const Rgb8Vec& color) noexcept
    {
        const FloatVector8 zero = FloatVector8::Zero();
        const FloatVector8 maxVal = FloatVector8::Replicate(255.0f);
        const IntVector8 r = color.R.Max(zero).Min(maxVal).RoundHalfAway().ToInt();
        const IntVector8 g = color.G.Max(zero).Min(maxVal).RoundHalfAway().ToInt();
        const IntVector8 b = color.B.Max(zero).Min(maxVal).RoundHalfAway().ToInt();
        const IntVector8 alpha = IntVector8::Replicate(static_cast<int32_t>(0xff000000u));
        return r | g.ShiftLeft(8) | b.ShiftLeft(16) | alpha;
    }

    Rgb8Vec FloodedShelfRgb(FloatVector8 rel_elev_km) noexcept
    {
        const FloatVector8 depth = Clamp01((-rel_elev_km) * FloatVector8::Replicate(0.4f));
        return LerpRgb(SolidRgb(64.0f, 134.0f, 168.0f), SolidRgb(28.0f, 62.0f, 102.0f), depth);
    }

    Rgb8Vec DryCrustRgb(FloatVector8 rel_elev_km) noexcept
    {
        const Rgb8Vec lowland = SolidRgb(98.0f, 152.0f, 108.0f);
        const Rgb8Vec craton = SolidRgb(196.0f, 178.0f, 118.0f);
        const Rgb8Vec shield = SolidRgb(176.0f, 122.0f, 82.0f);
        const Rgb8Vec peak = SolidRgb(238.0f, 232.0f, 224.0f);

        const FloatVector8 v05 = FloatVector8::Replicate(0.5f);
        const FloatVector8 v15 = FloatVector8::Replicate(1.5f);
        const Rgb8Vec lowBand = LerpRgb(lowland, craton, rel_elev_km * FloatVector8::Replicate(2.0f));
        const Rgb8Vec midBand = LerpRgb(craton, shield, rel_elev_km - v05);
        const Rgb8Vec highBand = LerpRgb(shield, peak, (rel_elev_km - v15) * FloatVector8::Replicate(1.0f / 1.5f));

        const VectorMask8 isLow = rel_elev_km.CompareLess(v05);
        const VectorMask8 isMid = rel_elev_km.CompareLess(v15);
        return SelectRgb(isLow, SelectRgb(isMid, highBand, midBand), lowBand);
    }

    IntVector8 ColorizeCrust8(FloatVector8 thick_km, FloatVector8 rel_elev_km, VectorMask8 is_coast) noexcept
    {
        const VectorMask8 isOcean = thick_km.CompareLessOrEqual(FloatVector8::Replicate(static_cast<float>(continuum::sphere::k_EpsKm)));
        const VectorMask8 isFlooded = rel_elev_km.CompareLess(FloatVector8::Zero());

        const Rgb8Vec dryBase = DryCrustRgb(rel_elev_km);
        const Rgb8Vec dryCoast = LerpRgb(dryBase, SolidRgb(232.0f, 240.0f, 248.0f), FloatVector8::Replicate(0.35f));
        const Rgb8Vec dryColor = SelectRgb(is_coast, dryBase, dryCoast);
        const Rgb8Vec landOrShelf = SelectRgb(isFlooded, dryColor, FloodedShelfRgb(rel_elev_km));
        return PackRgba8(SelectRgb(isOcean, landOrShelf, SolidRgb(16.0f, 32.0f, 58.0f)));
    }

    IntVector8 ColorizeStiffness8(FloatVector8 thick_km,
                                  FloatVector8 rel_elev_km,
                                  FloatVector8 trait,
                                  VectorMask8 is_coast) noexcept
    {
        const FloatVector8 zero = FloatVector8::Zero();
        const VectorMask8 isOcean = thick_km.CompareLessOrEqual(FloatVector8::Replicate(static_cast<float>(continuum::sphere::k_EpsKm)));
        const VectorMask8 isFlooded = rel_elev_km.CompareLess(zero);
        const VectorMask8 isNegTrait = trait.CompareLess(zero);

        const Rgb8Vec neutral = SolidRgb(126.0f, 134.0f, 146.0f);
        const Rgb8Vec beltColor = LerpRgb(neutral, SolidRgb(54.0f, 82.0f, 168.0f), -trait);
        const Rgb8Vec stiffColor = LerpRgb(neutral, SolidRgb(234.0f, 174.0f, 64.0f), trait);
        const Rgb8Vec base = SelectRgb(isNegTrait, stiffColor, beltColor);

        const Rgb8Vec floodedColor = LerpRgb(base, SolidRgb(22.0f, 52.0f, 86.0f), FloatVector8::Replicate(0.62f));
        const Rgb8Vec coastColor = LerpRgb(base, SolidRgb(240.0f, 244.0f, 250.0f), FloatVector8::Replicate(0.25f));
        const Rgb8Vec dryColor = SelectRgb(is_coast, base, coastColor);
        const Rgb8Vec landOrShelf = SelectRgb(isFlooded, dryColor, floodedColor);
        return PackRgba8(SelectRgb(isOcean, landOrShelf, SolidRgb(14.0f, 24.0f, 44.0f)));
    }

    IntVector8 ColorizeCombined8(FloatVector8 thick_km,
                                 FloatVector8 rel_elev_km,
                                 FloatVector8 trait,
                                 VectorMask8 is_coast) noexcept
    {
        const VectorMask8 isOcean = thick_km.CompareLessOrEqual(FloatVector8::Replicate(static_cast<float>(continuum::sphere::k_EpsKm)));
        const VectorMask8 isFlooded = rel_elev_km.CompareLess(FloatVector8::Zero());
        const FloatVector8 negTrait = Clamp01(-trait);

        const Rgb8Vec shelfBase = FloodedShelfRgb(rel_elev_km);
        const Rgb8Vec shelfColor = LerpRgb(shelfBase, SolidRgb(26.0f, 42.0f, 92.0f), negTrait * FloatVector8::Replicate(0.35f));

        const Rgb8Vec dryElev = DryCrustRgb(rel_elev_km);
        const Rgb8Vec dryBase = LerpRgb(dryElev, SolidRgb(42.0f, 58.0f, 118.0f), negTrait * FloatVector8::Replicate(0.62f));
        const Rgb8Vec dryCoast = LerpRgb(dryBase, SolidRgb(238.0f, 244.0f, 250.0f), FloatVector8::Replicate(0.42f));
        const Rgb8Vec dryColor = SelectRgb(is_coast, dryBase, dryCoast);

        const Rgb8Vec landOrShelf = SelectRgb(isFlooded, dryColor, shelfColor);
        return PackRgba8(SelectRgb(isOcean, landOrShelf, SolidRgb(14.0f, 28.0f, 52.0f)));
    }

    IntVector8 ColorizeCratonBlocks8(FloatVector8 thick_km,
                                     FloatVector8 rel_elev_km,
                                     IntVector8 craton_id,
                                     FloatVector8 trait,
                                     VectorMask8 is_coast) noexcept
    {
        const FloatVector8 zero = FloatVector8::Zero();
        const FloatVector8 one = FloatVector8::Replicate(1.0f);
        const VectorMask8 isOcean = thick_km.CompareLessOrEqual(FloatVector8::Replicate(static_cast<float>(continuum::sphere::k_EpsKm)));
        const VectorMask8 isFlooded = rel_elev_km.CompareLess(zero);
        const VectorMask8 isPlateau = craton_id.CompareLess(IntVector8::Zero());

        const FloatVector8 idFloat = FloatVector8::FromInt(craton_id.Max(IntVector8::Zero()));
        const FloatVector8 rawHue = idFloat * FloatVector8::Replicate(0.61803398875f);
        const FloatVector8 hue = rawHue - rawHue.Floor();
        const FloatVector8 h6 = hue * FloatVector8::Replicate(6.0f);
        const FloatVector8 hFloor = h6.Floor();
        const FloatVector8 frac = h6 - hFloor;
        const IntVector8 sector = hFloor.ToInt();

        const FloatVector8 thickNorm = ((thick_km - FloatVector8::Replicate(28.0f)) * FloatVector8::Replicate(1.0f / 18.0f))
                                           .Max(FloatVector8::Replicate(-0.5f))
                                           .Min(one);
        const FloatVector8 val = FloatVector8::Replicate(0.72f) + (FloatVector8::Replicate(0.16f) * thickNorm);
        const FloatVector8 sat = FloatVector8::Replicate(0.48f);
        const FloatVector8 p = val * (one - sat);
        const FloatVector8 q = val * (one - (sat * frac));
        const FloatVector8 t = val * (one - (sat * (one - frac)));

        const Rgb8Vec s0{ val, t, p };
        const Rgb8Vec s1{ q, val, p };
        const Rgb8Vec s2{ p, val, t };
        const Rgb8Vec s3{ p, q, val };
        const Rgb8Vec s4{ t, p, val };
        const Rgb8Vec s5{ val, p, q };

        Rgb8Vec hsv = s5;
        hsv = SelectRgb(sector.CompareEqual(IntVector8::Replicate(4)), hsv, s4);
        hsv = SelectRgb(sector.CompareEqual(IntVector8::Replicate(3)), hsv, s3);
        hsv = SelectRgb(sector.CompareEqual(IntVector8::Replicate(2)), hsv, s2);
        hsv = SelectRgb(sector.CompareEqual(IntVector8::Replicate(1)), hsv, s1);
        hsv = SelectRgb(sector.CompareEqual(IntVector8::Zero()), hsv, s0);

        const FloatVector8 scale255 = FloatVector8::Replicate(255.0f);
        Rgb8Vec cratonBase{ hsv.R * scale255, hsv.G * scale255, hsv.B * scale255 };

        const VectorMask8 isSuture = trait.CompareLess(FloatVector8::Replicate(-0.15f));
        const FloatVector8 sutureBlend = ((-trait) * FloatVector8::Replicate(0.65f)).Max(zero).Min(FloatVector8::Replicate(0.65f));
        cratonBase = SelectRgb(isSuture, cratonBase, LerpRgb(cratonBase, SolidRgb(22.0f, 30.0f, 52.0f), sutureBlend));

        const Rgb8Vec cratonFlooded = LerpRgb(cratonBase, SolidRgb(22.0f, 50.0f, 82.0f), FloatVector8::Replicate(0.62f));
        const Rgb8Vec cratonCoast = LerpRgb(cratonBase, SolidRgb(244.0f, 248.0f, 252.0f), FloatVector8::Replicate(0.45f));
        const Rgb8Vec cratonDry = SelectRgb(is_coast, cratonBase, cratonCoast);
        const Rgb8Vec cratonColor = SelectRgb(isFlooded, cratonDry, cratonFlooded);

        const Rgb8Vec plateauBase = SolidRgb(168.0f, 112.0f, 164.0f);
        const Rgb8Vec plateauFlooded = LerpRgb(plateauBase, SolidRgb(26.0f, 52.0f, 86.0f), FloatVector8::Replicate(0.58f));
        const Rgb8Vec plateauColor = SelectRgb(isFlooded, plateauBase, plateauFlooded);

        const Rgb8Vec landOrShelf = SelectRgb(isPlateau, cratonColor, plateauColor);
        return PackRgba8(SelectRgb(isOcean, landOrShelf, SolidRgb(14.0f, 26.0f, 46.0f)));
    }

    bool Differs(double a, double b) noexcept
    {
        return std::abs(a - b) > 1.0e-6;
    }
}

}
