#include "SphereControls.hpp"
#include "PlanetDescriptor.hpp"
#include "SphereTypes.hpp"
#include "Units.hpp"
#include <cmath>
#include <cstdint>
#include <optional>

namespace continuum::sphere
{
    namespace
    {
        constexpr double k_MiddleControl = 0.5;

        // values of one setting at control 0, 0.5 and 1
        struct SettingSpan
        {
            double Low;
            double Middle;
            double High;
        };

        constexpr SettingSpan k_ContinentShare{ .Low = 0.28, .Middle = 0.46, .High = 0.74 };
        constexpr SettingSpan k_WaterOceans{ .Low = 0.85, .Middle = 0.7, .High = 0.5 };

        // Dryness multiplies the water of Land: twice as much, the same, a seventh
        constexpr SettingSpan k_WaterFactorLog2{ .Low = 1.0, .Middle = 0.0, .High = -2.8 };

        // 1 is wear as in nature, and each end is a factor of four from the middle
        constexpr SettingSpan k_RiverWearLog2{ .Low = 0.0, .Middle = -2.0, .High = -4.0 };

        constexpr SettingSpan k_BlockCount{ .Low = 16.0, .Middle = 40.0, .High = 80.0 };
        constexpr SettingSpan k_BeltKm{ .Low = 700.0, .Middle = 560.0, .High = 400.0 };
        constexpr SettingSpan k_BeltShare{ .Low = 0.2, .Middle = 0.4, .High = 0.55 };
        constexpr SettingSpan k_MobileShare{ .Low = 0.05, .Middle = 0.2, .High = 0.3 };

        constexpr SettingSpan k_HotspotCount{ .Low = 3.0, .Middle = 10.0, .High = 20.0 };
        constexpr SettingSpan k_HotspotFrequency{ .Low = 0.5, .Middle = 1.0, .High = 2.0 };
        // the amount and not the number of floods: their number uses up the random numbers of the mantle, so it deals a new map
        constexpr SettingSpan k_FloodLava{ .Low = 0.0, .Middle = 1.0, .High = 2.5 };
        constexpr SettingSpan k_ArcRate{ .Low = 0.5, .Middle = 0.85, .High = 1.5 };

        // Exact at 0, 0.5 and 1.
        [[nodiscard]] double SettingAt(const SettingSpan& span, const std::optional<double>& control) noexcept;
        [[nodiscard]] int32_t CountAt(const SettingSpan& span, const std::optional<double>& control) noexcept;
        void WriteEarthlikeRecipe(RunOptions& out_options);
    }

    bool HasControls(const planet::PlanetControls& controls) noexcept
    {
        return controls.Land.has_value()
               || controls.Relief.has_value()
               || controls.Patchwork.has_value()
               || controls.Volcanoes.has_value()
               || controls.Dryness.has_value();
    }

    void ApplyControls(const planet::PlanetControls& controls, RunOptions& out_options)
    {
        WriteEarthlikeRecipe(out_options);

        out_options.LandFraction = SettingAt(k_ContinentShare, controls.Land);
        out_options.Planet.Crust.ContinentShare = out_options.LandFraction;

        const double waterOceans = SettingAt(k_WaterOceans, controls.Land)
                                   * std::exp2(SettingAt(k_WaterFactorLog2, controls.Dryness));
        out_options.Planet.Water.Water = planet::Mass{ waterOceans, planet::MassUnit::EarthOcean };

        out_options.RiverWear = std::exp2(SettingAt(k_RiverWearLog2, controls.Relief));

        out_options.TraitField.VoronoiCount = CountAt(k_BlockCount, controls.Patchwork);
        out_options.TraitField.VoronoiBeltKm = SettingAt(k_BeltKm, controls.Patchwork);
        out_options.TraitField.VoronoiBeltShare = SettingAt(k_BeltShare, controls.Patchwork);
        out_options.TraitField.VoronoiMobileShare = SettingAt(k_MobileShare, controls.Patchwork);

        out_options.DriveShape.HotspotCount = CountAt(k_HotspotCount, controls.Volcanoes);
        out_options.DriveShape.HotspotFrequency = SettingAt(k_HotspotFrequency, controls.Volcanoes);
        out_options.Planet.Art.HotspotFrequency = out_options.DriveShape.HotspotFrequency;
        out_options.LipScale = SettingAt(k_FloodLava, controls.Volcanoes);
        out_options.Planet.Art.FloodBasaltScale = out_options.LipScale;
        out_options.ArcDepositRate = SettingAt(k_ArcRate, controls.Volcanoes);
    }

    namespace
    {
        double SettingAt(const SettingSpan& span, const std::optional<double>& control) noexcept
        {
            const double position = control.value_or(k_MiddleControl);

            if (position <= k_MiddleControl)
            {
                return std::lerp(span.Low, span.Middle, position / k_MiddleControl);
            }

            return std::lerp(span.Middle, span.High, (position - k_MiddleControl) / (1.0 - k_MiddleControl));
        }

        int32_t CountAt(const SettingSpan& span, const std::optional<double>& control) noexcept
        {
            return static_cast<int32_t>(std::lround(SettingAt(span, control)));
        }

        void WriteEarthlikeRecipe(RunOptions& out_options)
        {
            out_options.SpanMy = 445.0;
            out_options.Argand = 0.25;
            out_options.TraitLog2Span = 4.0;
            out_options.TerraneCount = 10;
            out_options.ArcGroups = 1.0;
            out_options.ArcPauses = 1.0;
            out_options.HotspotGroups = 1.0;
            out_options.HotspotScale = 1.4;
            out_options.Planet.Art.HotspotScale = 1.4;
            out_options.WaveWear = 1.0;
            out_options.RainFromSea = 1.0;
            out_options.TrenchScrape = 1.0;
            out_options.QuietCoast = 40.0;

            out_options.ContinentShape.MacroFreq = 1.2;
            out_options.ContinentShape.WarpAmp = 0.6;
            out_options.ContinentShape.CoastRampKm = 100.0;
            out_options.ContinentShape.CratonThickSpreadKm = 2.0;
            out_options.ContinentShape.CratonOutlineMix = 0.7;
            out_options.ContinentShape.CratonIsolation = 0.35;

            out_options.TraitField.VoronoiBeltSpread = 2.5;
            out_options.TraitField.VoronoiBeltGaps = 0.4;

            out_options.DriveShape.CellCount = 10;
            out_options.DriveShape.SpeedScale = 1.8;
            out_options.DriveShape.WaveMy = 100.0;
            out_options.DriveShape.WaveBlend = 0.75;
        }
    }
}
