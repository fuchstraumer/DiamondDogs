#include "StartPreviewMap.hpp"
#include "SphereConstants.hpp"
#include "SphereContinents.hpp"
#include "SphereMesh.hpp"
#include "SphereOptions.hpp"
#include "SphereTypes.hpp"
#include "geo/Healpix.hpp"
#include "math/MathDouble.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
    struct Rgba8
    {
        uint8_t R;
        uint8_t G;
        uint8_t B;
        uint8_t A;
    };

    Rgba8 LerpColor(Rgba8 a, Rgba8 b, double t) noexcept;
    Rgba8 ColorCrustThickness(double thick_km, bool is_coast) noexcept;
    Rgba8 ColorStiffness(double thick_km, double trait, bool is_coast) noexcept;
    Rgba8 ColorCombined(double thick_km, double trait, bool is_coast) noexcept;
    Rgba8 ColorCratonBlock(double thick_km, int32_t craton_id, double trait, bool is_coast) noexcept;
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
            pixelToCell[rowOffset + static_cast<size_t>(x)] = static_cast<uint32_t>(nested);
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

    const auto tEnd = std::chrono::steady_clock::now();
    lastBuildMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();
}

void StartPreviewMap::RenderToRgba(PreviewLayer layer, std::span<uint8_t> out_rgba) const
{
    const size_t pixelCount = static_cast<size_t>(k_PreviewWidth) * static_cast<size_t>(k_PreviewHeight);

    if (out_rgba.size() < pixelCount * 4u || scene.T0.empty() || pixelToCell.size() != pixelCount)
    {
        return;
    }

    const size_t cellCount = scene.T0.size();
    std::vector<uint8_t> isCoast(cellCount, 0u);

    for (int32_t e = 0; e < mesh.EdgeCount; ++e)
    {
        const size_t eIdx = static_cast<size_t>(e);
        const uint32_t a = mesh.EdgeCells[eIdx * 2u];
        const uint32_t b = mesh.EdgeCells[(eIdx * 2u) + 1u];
        const bool landA = static_cast<double>(scene.T0[a]) > continuum::sphere::k_EpsKm;
        const bool landB = static_cast<double>(scene.T0[b]) > continuum::sphere::k_EpsKm;

        if (landA != landB)
        {
            isCoast[landA ? a : b] = 1u;
        }
    }

    for (size_t p = 0u; p < pixelCount; ++p)
    {
        const uint32_t cell = pixelToCell[p];
        const double thick = static_cast<double>(scene.T0[cell]);
        const double trait = (thick > continuum::sphere::k_EpsKm)
            ? std::clamp(static_cast<double>(scene.Trait0[cell]) / thick, -1.0, 1.0)
            : 0.0;
        const bool coast = (isCoast[cell] != 0u);
        Rgba8 color{ 14u, 24u, 42u, 255u };

        switch (layer)
        {
        case PreviewLayer::CrustThickness:
            color = ColorCrustThickness(thick, coast);
            break;
        case PreviewLayer::Stiffness:
            color = ColorStiffness(thick, trait, coast);
            break;
        case PreviewLayer::CratonBlocks:
            color = ColorCratonBlock(thick, cratonIds[cell], trait, coast);
            break;
        case PreviewLayer::Combined:
        default:
            color = ColorCombined(thick, trait, coast);
            break;
        }

        const size_t dst = p * 4u;
        out_rgba[dst + 0u] = color.R;
        out_rgba[dst + 1u] = color.G;
        out_rgba[dst + 2u] = color.B;
        out_rgba[dst + 3u] = color.A;
    }
}

const continuum::sphere::StartPreviewMetrics& StartPreviewMap::Metrics() const noexcept
{
    return metrics;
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
    Rgba8 LerpColor(Rgba8 a, Rgba8 b, double t) noexcept
    {
        const double u = std::clamp(t, 0.0, 1.0);
        const auto mix = [u](uint8_t ca, uint8_t cb) noexcept -> uint8_t
        {
            return static_cast<uint8_t>(std::lround(static_cast<double>(ca) + (u * (static_cast<double>(cb) - static_cast<double>(ca)))));
        };
        return Rgba8{ mix(a.R, b.R), mix(a.G, b.G), mix(a.B, b.B), 255u };
    }

    Rgba8 ColorCrustThickness(double thick_km, bool is_coast) noexcept
    {
        if (thick_km <= continuum::sphere::k_EpsKm)
        {
            return Rgba8{ 16u, 32u, 58u, 255u };
        }

        const Rgba8 shelf{ 52u, 118u, 148u, 255u };
        const Rgba8 lowland{ 98u, 152u, 108u, 255u };
        const Rgba8 craton{ 196u, 178u, 118u, 255u };
        const Rgba8 shield{ 176u, 122u, 82u, 255u };
        const Rgba8 peak{ 238u, 232u, 224u, 255u };

        Rgba8 base = shelf;

        if (thick_km < 26.0)
        {
            base = LerpColor(shelf, lowland, thick_km / 26.0);
        }
        else if (thick_km < 36.0)
        {
            base = LerpColor(lowland, craton, (thick_km - 26.0) / 10.0);
        }
        else if (thick_km < 46.0)
        {
            base = LerpColor(craton, shield, (thick_km - 36.0) / 10.0);
        }
        else
        {
            base = LerpColor(shield, peak, (thick_km - 46.0) / 10.0);
        }

        if (is_coast)
        {
            return LerpColor(base, Rgba8{ 232u, 240u, 248u, 255u }, 0.35);
        }

        return base;
    }

    Rgba8 ColorStiffness(double thick_km, double trait, bool is_coast) noexcept
    {
        if (thick_km <= continuum::sphere::k_EpsKm)
        {
            return Rgba8{ 14u, 24u, 44u, 255u };
        }

        const Rgba8 belt{ 54u, 82u, 168u, 255u };
        const Rgba8 neutral{ 126u, 134u, 146u, 255u };
        const Rgba8 stiff{ 234u, 174u, 64u, 255u };

        Rgba8 base = (trait < 0.0) ? LerpColor(neutral, belt, -trait) : LerpColor(neutral, stiff, trait);

        if (is_coast)
        {
            return LerpColor(base, Rgba8{ 240u, 244u, 250u, 255u }, 0.25);
        }

        return base;
    }

    Rgba8 ColorCombined(double thick_km, double trait, bool is_coast) noexcept
    {
        if (thick_km <= continuum::sphere::k_EpsKm)
        {
            return Rgba8{ 14u, 28u, 52u, 255u };
        }

        const Rgba8 elev = ColorCrustThickness(thick_km, false);
        const Rgba8 suture{ 42u, 58u, 118u, 255u };
        const double beltBlend = std::clamp(-trait, 0.0, 1.0) * 0.62;
        Rgba8 base = LerpColor(elev, suture, beltBlend);

        if (is_coast)
        {
            return LerpColor(base, Rgba8{ 238u, 244u, 250u, 255u }, 0.42);
        }

        return base;
    }

    Rgba8 ColorCratonBlock(double thick_km, int32_t craton_id, double trait, bool is_coast) noexcept
    {
        if (thick_km <= continuum::sphere::k_EpsKm)
        {
            return Rgba8{ 14u, 26u, 46u, 255u };
        }

        if (craton_id < 0)
        {
            // Oceanic plateau terrane.
            return Rgba8{ 168u, 112u, 164u, 255u };
        }

        const double hue = std::fmod(static_cast<double>(craton_id) * 0.61803398875, 1.0);
        const double h6 = hue * 6.0;
        const double f = h6 - std::floor(h6);
        const double sat = 0.48;
        const double val = 0.72 + (0.16 * std::clamp((thick_km - 28.0) / 18.0, -0.5, 1.0));
        const double p = val * (1.0 - sat);
        const double q = val * (1.0 - (sat * f));
        const double t = val * (1.0 - (sat * (1.0 - f)));

        double r = val;
        double g = t;
        double b = p;
        const int32_t sector = static_cast<int32_t>(std::floor(h6)) % 6;

        switch (sector)
        {
        case 0:
            r = val;
            g = t;
            b = p;
            break;
        case 1:
            r = q;
            g = val;
            b = p;
            break;
        case 2:
            r = p;
            g = val;
            b = t;
            break;
        case 3:
            r = p;
            g = q;
            b = val;
            break;
        case 4:
            r = t;
            g = p;
            b = val;
            break;
        default:
            r = val;
            g = p;
            b = q;
            break;
        }

        Rgba8 base
        {
            static_cast<uint8_t>(std::clamp(std::lround(r * 255.0), 0l, 255l)),
            static_cast<uint8_t>(std::clamp(std::lround(g * 255.0), 0l, 255l)),
            static_cast<uint8_t>(std::clamp(std::lround(b * 255.0), 0l, 255l)),
            255u,
        };

        if (trait < -0.15)
        {
            base = LerpColor(base, Rgba8{ 22u, 30u, 52u, 255u }, std::clamp(-trait * 0.65, 0.0, 0.65));
        }

        if (is_coast)
        {
            return LerpColor(base, Rgba8{ 244u, 248u, 252u, 255u }, 0.45);
        }

        return base;
    }

    bool Differs(double a, double b) noexcept
    {
        return std::abs(a - b) > 1.0e-6;
    }
}

}
