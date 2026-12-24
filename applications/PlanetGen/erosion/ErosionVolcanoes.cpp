#include "ErosionVolcanoes.hpp"
#include "ErosionFlood.hpp"
#include "math/MathWide.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <numeric>

namespace
{
    using planet::erosion::EruptionKind;
    using planet::erosion::LavaKind;

    // The middle rock: the geometric mean of the rock at the surface of the two test places (0.47 and 0.55).
    constexpr double k_MiddleRock = 0.5;
    // Lava does not climb into a cell with this need.
    constexpr float k_NoLavaM = 1.0e9f;
    // Lava that runs into the sea fills this much of the depth and no more.
    constexpr float k_ShoreDepthM = 100.0f;
    // samples per cell side for the shape of a volcano
    constexpr int32_t k_ShapeSamples = 4;
    // the width of the ring where the floor of a caldera bends up to its rim
    constexpr double k_RimWidthM = 3000.0;

    // The surface of fresh lava falls with SlopeTop at the vent and with SlopeFoot far from it. CurveM is how fast it changes.
    struct VolcanoShape
    {
        LavaKind Lava;
        double SlopeTop;
        double SlopeFoot;
        double CurveM;
        double ReachM;
    };

    [[nodiscard]] VolcanoShape ShapeOf(EruptionKind kind) noexcept;
    // How far the surface at a distance from the vent lies below the summit.
    [[nodiscard]] double DropM(const VolcanoShape& shape, double distance_m) noexcept;
    // The part of an eruption that falls into a window.
    [[nodiscard]] double ShareInWindow(const planet::erosion::Eruption& eruption, double from_yr, double to_yr) noexcept;
}

namespace planet::erosion
{
    std::optional<EruptionKind> ParseEruptionKind(std::string_view name) noexcept
    {
        if (name == "stratovolcano")
        {
            return EruptionKind::Stratovolcano;
        }

        if (name == "shield")
        {
            return EruptionKind::Shield;
        }

        if (name == "ash_flow")
        {
            return EruptionKind::AshFlow;
        }

        if (name == "dome")
        {
            return EruptionKind::Dome;
        }

        if (name == "fissure")
        {
            return EruptionKind::Fissure;
        }

        return std::nullopt;
    }

    double ContrastedStrength(double erodibility, double rock_contrast) noexcept
    {
        return k_MiddleRock * std::pow(erodibility / k_MiddleRock, rock_contrast);
    }

    std::array<std::array<float, 4>, k_LavaKindCount> LavaRockProps(double rock_contrast) noexcept
    {
        struct Rock
        {
            double Erodibility;
            double Diffusivity;
            double TalusDeg;
            double ScreeDeg;
        };
        // The rock table of the patch tool (RockOf). With 0.8 for cones of ash and rubble, a cone was gone 1.5 My after its last eruption.
        constexpr std::array<Rock, k_LavaKindCount> k_Rocks
        {
            Rock{ 1.00, 1.00, 40.0, 35.0 },
            Rock{ 0.40, 0.70, 44.0, 35.0 },
            Rock{ 0.30, 0.60, 46.0, 35.0 },
            Rock{ 0.60, 0.90, 44.0, 34.0 },
            Rock{ 0.40, 0.70, 44.0, 35.0 },
        };
        constexpr double k_ToRad = std::numbers::pi / 180.0;
        std::array<std::array<float, 4>, k_LavaKindCount> props{};

        for (size_t i = 0u; i < k_Rocks.size(); ++i)
        {
            props[i] =
            {
                static_cast<float>(ContrastedStrength(k_Rocks[i].Erodibility, rock_contrast)),
                static_cast<float>(k_Rocks[i].Diffusivity),
                static_cast<float>(std::tan(k_Rocks[i].TalusDeg * k_ToRad)),
                static_cast<float>(std::tan(k_Rocks[i].ScreeDeg * k_ToRad)),
            };
        }

        return props;
    }

    uint32_t SurfaceFamily(const geo::StrataGpuModel& model, uint32_t rock_layer) noexcept
    {
        if (rock_layer >= k_FirstLavaLayer)
        {
            const bool isBasalt = (rock_layer - k_FirstLavaLayer) == static_cast<uint32_t>(LavaKind::Basalt);
            return static_cast<uint32_t>(isBasalt ? geo::RockFamily::MaficVolcanic : geo::RockFamily::FelsicVolcanic);
        }

        return model.Layers[std::min(rock_layer, geo::k_StrataMaxLayers)].Info[0];
    }

    void SettleLava(std::span<const float> wear_m, std::span<LavaCell> io_lava) noexcept
    {
        const math::FloatVector8 zero = math::FloatVector8::Zero();
        const size_t wideCount = io_lava.size() & ~size_t{ 7u };

        for (size_t i = 0u; i < wideCount; i += 8u)
        {
            // LeftM, WearMarkM, WornM, Kind
            float* cells = &io_lava[i].LeftM;
            const math::FloatVector8x4 lava = math::LoadInterleaved4(cells);
            const math::FloatVector8 wear = math::FloatVector8::Load(wear_m.data() + i);
            const math::FloatVector8 worn = lava.First.Min((wear - lava.Second).Max(zero));
            math::StoreInterleaved4(cells, lava.First - worn, wear, lava.Third + worn, lava.Fourth);
        }

        for (size_t i = wideCount; i < io_lava.size(); ++i)
        {
            LavaCell& lava = io_lava[i];
            const float worn = std::min(lava.LeftM, std::max(wear_m[i] - lava.WearMarkM, 0.0f));
            lava.LeftM -= worn;
            lava.WearMarkM = wear_m[i];
            lava.WornM += worn;
        }
    }

    void VolcanoController::Init(const VolcanoGrid& volcano_grid, std::span<const Eruption> all_eruptions, double strength)
    {
        const size_t cellCount = static_cast<size_t>(volcano_grid.Width) * static_cast<size_t>(volcano_grid.Height);
        grid = volcano_grid;
        eruptions.assign(all_eruptions.begin(), all_eruptions.end());

        for (Eruption& eruption : eruptions)
        {
            eruption.VolumeM3 *= strength;
            eruption.SinkM *= strength;
        }

        hasErupted.assign(eruptions.size(), 0u);
        Flux.assign(cellCount, LavaFlux{ .RateMYr = 0.0f, .Kind = 0.0f });
        SinkRate.assign(cellCount, 0.0f);
        VolumeM3 = 0.0;
        Eruptions = 0;
    }

    bool VolcanoController::IsActive() const noexcept
    {
        return !eruptions.empty();
    }

    void VolcanoController::PlanWindow(const VolcanoGround& ground, double from_yr, double to_yr, double span_yr)
    {
        std::ranges::fill(Flux, LavaFlux{ .RateMYr = 0.0f, .Kind = 0.0f });
        std::ranges::fill(SinkRate, 0.0f);
        planned.resize(ground.BedrockH.size());

        const math::FloatVector8 seaLevel = math::FloatVector8::Replicate(ground.SeaLevelM);
        const math::FloatVector8 shoreFloor =
            math::FloatVector8::Replicate(ground.SeaLevelM - k_ShoreDepthM);

        // the last group overlaps the one before it; a level has more than 8 cells
        for (size_t next = 0u; next < planned.size(); next += 8u)
        {
            const size_t i = std::min(next, planned.size() - 8u);
            const math::FloatVector8 ocean = math::FloatVector8::Load(ground.OceanBase.data() + i);
            const math::FloatVector8 bedrock = math::FloatVector8::Load(ground.BedrockH.data() + i);
            const math::FloatVector8 sediment = math::FloatVector8::Load(ground.SedimentH.data() + i);
            const math::FloatVector8 height = bedrock + sediment;
            const math::VectorMask8 isOcean = ocean.CompareLess(seaLevel);
            math::Select(isOcean, height, height.Max(shoreFloor)).Store(planned.data() + i);
        }

        for (size_t e = 0u; e < eruptions.size(); ++e)
        {
            const Eruption& eruption = eruptions[e];
            const double share = ShareInWindow(eruption, from_yr, to_yr);

            if (share <= 0.0)
            {
                continue;
            }

            const double before = VolumeM3;
            // The ash goes over the ground before the ground sinks: else the hole would swallow all of it.
            pourLava(ground, eruption, share * eruption.VolumeM3, span_yr);

            if (eruption.SinkM > 0.0)
            {
                sinkGround(eruption, share, span_yr);
            }

            if (VolumeM3 > before && hasErupted[e] == 0u)
            {
                hasErupted[e] = 1u;
                ++Eruptions;
            }
        }
    }

    VolcanoController::Window VolcanoController::windowAround(const Eruption& eruption, double reach_m) const noexcept
    {
        const double column = (eruption.XM - grid.OriginXM) / grid.DxM;
        const double row = (eruption.YM - grid.OriginYM) / grid.DxM;
        const int32_t reach = static_cast<int32_t>(std::ceil(reach_m / grid.DxM)) + 1;
        return Window
        {
            .X0 = static_cast<int32_t>(std::lround(column)) - reach,
            .Y0 = static_cast<int32_t>(std::lround(row)) - reach,
            .Width = (2 * reach) + 1,
            .Height = (2 * reach) + 1,
        };
    }

    void VolcanoController::pourLava(const VolcanoGround& ground, const Eruption& eruption, double volume_m3, double span_yr)
    {
        const VolcanoShape shape = ShapeOf(eruption.Kind);
        const Window window = windowAround(eruption, shape.ReachM);

        if (window.X0 >= grid.Width || window.Y0 >= grid.Height || window.X0 + window.Width <= 0 || window.Y0 + window.Height <= 0)
        {
            return;
        }

        const size_t windowCells = static_cast<size_t>(window.Width) * static_cast<size_t>(window.Height);
        needed.resize(windowCells);
        reached.resize(windowCells);
        seedHeights.assign(windowCells, 0.0f);
        isSeed.assign(windowCells, 0u);
        // Past the edge of the grid the ground goes on as it is at the edge, so a volcano on the edge gets its right share.
        const auto gridCellOf = [&](int32_t x, int32_t y) -> size_t
        {
            const int32_t gridX = std::clamp(window.X0 + x, 0, grid.Width - 1);
            const int32_t gridY = std::clamp(window.Y0 + y, 0, grid.Height - 1);
            return (static_cast<size_t>(gridY) * static_cast<size_t>(grid.Width)) + static_cast<size_t>(gridX);
        };

        // The height that the summit needs before lava stands in a cell.
        for (int32_t y = 0; y < window.Height; ++y)
        {
            for (int32_t x = 0; x < window.Width; ++x)
            {
                const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(window.Width)) + static_cast<size_t>(x);
                const double centreX = grid.OriginXM + (static_cast<double>(window.X0 + x) * grid.DxM) - eruption.XM;
                const double centreY = grid.OriginYM + (static_cast<double>(window.Y0 + y) * grid.DxM) - eruption.YM;

                if (std::hypot(centreX, centreY) > shape.ReachM)
                {
                    needed[i] = k_NoLavaM;
                    continue;
                }

                double drop = 0.0;

                for (int32_t sample = 0; sample < k_ShapeSamples * k_ShapeSamples; ++sample)
                {
                    const double offsetX = ((static_cast<double>(sample % k_ShapeSamples) + 0.5) / k_ShapeSamples) - 0.5;
                    const double offsetY = ((static_cast<double>(sample / k_ShapeSamples) + 0.5) / k_ShapeSamples) - 0.5;
                    drop += DropM(shape, std::hypot(centreX + (offsetX * grid.DxM), centreY + (offsetY * grid.DxM)));
                }

                drop /= static_cast<double>(k_ShapeSamples * k_ShapeSamples);
                needed[i] = planned[gridCellOf(x, y)] + static_cast<float>(drop);
            }
        }

        // The lowest summit whose lava finds a way to each cell.
        const size_t vent = (static_cast<size_t>(window.Height / 2) * static_cast<size_t>(window.Width)) + static_cast<size_t>(window.Width / 2);
        seedHeights[vent] = needed[vent];
        isSeed[vent] = 1u;
        PriorityFlood(window.Width, window.Height, needed, seedHeights, isSeed, 0.0f, reached);
        order.clear();
        const math::FloatVector8 noLava = math::FloatVector8::Replicate(k_NoLavaM);
        const size_t wideCells = windowCells & ~size_t{ 7u };

        for (size_t i = 0u; i < wideCells; i += 8u)
        {
            uint32_t bits = math::FloatVector8::Load(reached.data() + i).CompareLess(noLava).LaneBits();

            while (bits != 0u)
            {
                order.push_back(static_cast<int32_t>(i) + std::countr_zero(bits));
                bits &= bits - 1u;
            }
        }

        for (size_t i = wideCells; i < windowCells; ++i)
        {
            if (reached[i] < k_NoLavaM)
            {
                order.push_back(static_cast<int32_t>(i));
            }
        }

        const auto isReachedFirst = [&](int32_t a, int32_t b) -> bool
        {
            const float heightA = reached[static_cast<size_t>(a)];
            const float heightB = reached[static_cast<size_t>(b)];
            return (heightA != heightB) ? (heightA < heightB) : (a < b);
        };
        std::ranges::sort(order, isReachedFirst);

        // The summit height that holds the volume.
        const double cellAreaM2 = grid.DxM * grid.DxM;
        const double wantedM = volume_m3 / cellAreaM2;
        double summit = 0.0;
        double neededSum = 0.0;
        size_t filled = 0u;

        while (filled < order.size())
        {
            neededSum += static_cast<double>(needed[static_cast<size_t>(order[filled])]);
            ++filled;
            summit = (wantedM + neededSum) / static_cast<double>(filled);

            if (filled < order.size() && summit <= static_cast<double>(reached[static_cast<size_t>(order[filled])]))
            {
                break;
            }
        }

        const auto depthAt = [&](int32_t cell) -> double
        {
            return std::max(summit - static_cast<double>(needed[static_cast<size_t>(cell)]), 0.0);
        };
        double depthSum = 0.0;

        for (size_t k = 0u; k < filled; ++k)
        {
            depthSum += depthAt(order[k]);
        }

        // Not 1 only where the lava has just passed a sill and does not fill the hollow behind it.
        const double toVolume = (depthSum > 0.0) ? (wantedM / depthSum) : 0.0;

        for (size_t k = 0u; k < filled; ++k)
        {
            const int32_t x = order[k] % window.Width;
            const int32_t y = order[k] / window.Width;
            const int32_t gridX = window.X0 + x;
            const int32_t gridY = window.Y0 + y;

            // The border of a level follows the level above.
            if (gridX < 1 || gridY < 1 || gridX + 1 >= grid.Width || gridY + 1 >= grid.Height)
            {
                continue;
            }

            const size_t cell = gridCellOf(x, y);
            const double depth = toVolume * depthAt(order[k]);

            if (depth <= 0.0 || ground.OceanBase[cell] < ground.SeaLevelM)
            {
                continue;
            }

            planned[cell] += static_cast<float>(depth);
            Flux[cell].RateMYr += static_cast<float>(depth / span_yr);
            Flux[cell].Kind = static_cast<float>(shape.Lava);
            VolumeM3 += depth * cellAreaM2;
        }
    }

    void VolcanoController::sinkGround(const Eruption& eruption, double share, double span_yr)
    {
        const Window window = windowAround(eruption, eruption.SinkRadiusM + k_RimWidthM);

        for (int32_t y = std::max(window.Y0, 1); y < std::min(window.Y0 + window.Height, grid.Height - 1); ++y)
        {
            for (int32_t x = std::max(window.X0, 1); x < std::min(window.X0 + window.Width, grid.Width - 1); ++x)
            {
                const double offsetX = grid.OriginXM + (static_cast<double>(x) * grid.DxM) - eruption.XM;
                const double offsetY = grid.OriginYM + (static_cast<double>(y) * grid.DxM) - eruption.YM;
                const double inside = std::clamp(((eruption.SinkRadiusM - std::hypot(offsetX, offsetY)) / k_RimWidthM) + 0.5, 0.0, 1.0);
                const double sinkM = share * eruption.SinkM * inside * inside * (3.0 - (2.0 * inside));
                const size_t cell = (static_cast<size_t>(y) * static_cast<size_t>(grid.Width)) + static_cast<size_t>(x);
                planned[cell] -= static_cast<float>(sinkM);
                SinkRate[cell] += static_cast<float>(sinkM / span_yr);
            }
        }
    }
}

namespace
{
    VolcanoShape ShapeOf(EruptionKind kind) noexcept
    {
        switch (kind)
        {
        case EruptionKind::Shield:
            return { LavaKind::Basalt, 0.10, 0.05, 20000.0, 80000.0 };
        case EruptionKind::AshFlow:
            return { LavaKind::Tuff, 0.03, 0.012, 10000.0, 80000.0 };
        case EruptionKind::Dome:
            return { LavaKind::Rhyolite, 0.25, 0.05, 1500.0, 20000.0 };
        case EruptionKind::Fissure:
            return { LavaKind::Basalt, 0.15, 0.03, 2000.0, 20000.0 };
        default:
            return { LavaKind::Composite, 0.60, 0.07, 5000.0, 25000.0 };
        }
    }

    double DropM(const VolcanoShape& shape, double distance_m) noexcept
    {
        const double steepPart = (shape.SlopeTop - shape.SlopeFoot) * shape.CurveM * (1.0 - std::exp(-distance_m / shape.CurveM));
        return (shape.SlopeFoot * distance_m) + steepPart;
    }

    double ShareInWindow(const planet::erosion::Eruption& eruption, double from_yr, double to_yr) noexcept
    {
        const double overlapYr = std::min(eruption.EndYr, to_yr) - std::max(eruption.StartYr, from_yr);
        const double lifeYr = eruption.EndYr - eruption.StartYr;
        return (lifeYr > 0.0) ? std::clamp(overlapYr / lifeYr, 0.0, 1.0) : 0.0;
    }
}
