#include "ErosionLedger.hpp"
#include "ErosionTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using planet::erosion::AuditField;
    using planet::erosion::AuditSlot;
    using planet::erosion::k_AuditFieldCount;
    using planet::erosion::k_AuditSlotCount;

    // One record of the ledger: the sums of one pass in one step, in metres times cells.
    struct Record
    {
        std::span<const float> Values;

        [[nodiscard]] double Get(AuditField field) const
        {
            return static_cast<double>(Values[static_cast<size_t>(field)]);
        }

        [[nodiscard]] double GroundAll() const
        {
            return Get(AuditField::DBedLand) + Get(AuditField::DSedLand) +
                   Get(AuditField::DBedOcean) + Get(AuditField::DSedOcean) +
                   Get(AuditField::DBedBorder) + Get(AuditField::DSedBorder);
        }

        [[nodiscard]] double GroundLand() const
        {
            return Get(AuditField::DBedLand) + Get(AuditField::DSedLand);
        }

        [[nodiscard]] double GroundOffLand() const
        {
            return Get(AuditField::DBedOcean) + Get(AuditField::DSedOcean) +
                   Get(AuditField::DBedBorder) + Get(AuditField::DSedBorder);
        }

        [[nodiscard]] double IceAll() const
        {
            return Get(AuditField::DIceLand) + Get(AuditField::DIceOcean) + Get(AuditField::DIceBorder);
        }
    };

    struct Break
    {
        int32_t Step;
        std::string Rule;
        std::string Detail;
    };

    struct SlotSummary
    {
        AuditSlot Slot;
        std::array<double, k_AuditFieldCount> Totals{};
        double MaxRaise{ 0.0 };
        double MaxLower{ 0.0 };
        double MaxBedRaise{ 0.0 };
        int64_t BreakCount{ 0 };
        std::optional<Break> FirstBreak;
        std::vector<double> SeriesGroundLand;
        std::vector<double> SeriesCreated;
        std::vector<double> SeriesOffLand;
        std::vector<double> SeriesIce;
        std::vector<double> SeriesMaxRaise;
    };

    [[nodiscard]] bool IsMaxField(AuditField field)
    {
        return field == AuditField::MaxRaise || field == AuditField::MaxLower ||
               field == AuditField::MaxBedRaise || field == AuditField::WorstNegSed;
    }

    // Mass that a pass moves between cells conserves only to float rounding of the stored heights: half an ulp per
    // changed cell at random sign. The floor per cell is 4 ulp of the highest height (1e-3 m at 2 to 4 km, the old fixed
    // value, which stays the minimum). An iterated pass rounds every cell once per iteration, so the floor grows with the
    // square root of cells times iterations.
    [[nodiscard]] double NoiseFloor(double cell_count, double iterations, double abs_moved, double cell_floor_m)
    {
        return (cell_floor_m * std::sqrt(cell_count * iterations)) + (1.0e-6 * abs_moved);
    }

    [[nodiscard]] double CellFloorM(double max_abs_height_m)
    {
        const float h = static_cast<float>(std::max(max_abs_height_m, 1.0));
        const double ulp = static_cast<double>(std::nextafter(h, std::numeric_limits<float>::infinity()) - h);
        return std::max(4.0 * ulp, 1.0e-3);
    }

    void AddBreak(SlotSummary& summary, int32_t step, std::string rule, std::string detail)
    {
        ++summary.BreakCount;

        if (!summary.FirstBreak.has_value())
        {
            summary.FirstBreak = Break{ .Step = step, .Rule = std::move(rule), .Detail = std::move(detail) };
        }
    }

    // The contract of each pass, per step record. cell_m3 converts metres times cells to cubic metres.
    void CheckRecord(SlotSummary& summary,
                     const Record& rec,
                     int32_t step,
                     double cell_count,
                     double cell_m3,
                     double initial_land_u_sum,
                     double feed_removed,
                     double iterations,
                     double cell_floor_m)
    {
        const double noise = NoiseFloor(cell_count, iterations, rec.Get(AuditField::AbsMoved), cell_floor_m);

        if (rec.Get(AuditField::NonFinite) > 0.0)
        {
            AddBreak(summary, step, "finite", std::format("{:.0f} cells hold NaN or Inf", rec.Get(AuditField::NonFinite)));
        }

        if (rec.Get(AuditField::NegSed) > 0.0)
        {
            AddBreak(summary, step, "sediment>=0", std::format("{:.0f} cells below zero, worst {:.3f} m",
                                                                rec.Get(AuditField::NegSed), rec.Get(AuditField::WorstNegSed)));
        }

        if (rec.Get(AuditField::NegIce) > 0.0)
        {
            AddBreak(summary, step, "ice>=0", std::format("{:.0f} cells below zero", rec.Get(AuditField::NegIce)));
        }

        const auto checkNoIce = [&]()
        {
            if (std::abs(rec.IceAll()) > noise)
            {
                AddBreak(summary, step, "ice unchanged", std::format("ice changed by {:.4g} m3", rec.IceAll() * cell_m3));
            }
        };

        const auto checkNoOffLand = [&]()
        {
            if (std::abs(rec.GroundOffLand()) > noise)
            {
                AddBreak(summary, step, "ocean and border unchanged",
                         std::format("ocean and border ground changed by {:.4g} m3", rec.GroundOffLand() * cell_m3));
            }
        };

        const auto checkNoCreation = [&]()
        {
            if (rec.GroundAll() > noise)
            {
                AddBreak(summary, step, "no mass from nothing",
                         std::format("ground volume grew by {:.4g} m3 ({:.3g} of the volume moved)",
                                     rec.GroundAll() * cell_m3,
                                     rec.GroundAll() / std::max(0.5 * rec.Get(AuditField::AbsMoved), 1.0e-30)));
            }
        };

        const auto checkBedNotRaised = [&]()
        {
            if (rec.Get(AuditField::BedRaised) > 0.0)
            {
                AddBreak(summary, step, "bedrock not raised",
                         std::format("{:.0f} cells, max +{:.3f} m", rec.Get(AuditField::BedRaised), rec.Get(AuditField::MaxBedRaise)));
            }
        };

        switch (summary.Slot)
        {
            case AuditSlot::Amplify:
            {
                const double uSum = rec.Get(AuditField::SumULand);
                const double rel = (initial_land_u_sum != 0.0) ? ((uSum - initial_land_u_sum) / initial_land_u_sum) : 0.0;

                if (std::abs(rel) > 1.0e-3)
                {
                    AddBreak(summary, step, "land mean of U kept",
                             std::format("sum of U over land changed by {:+.3f} % ({:.6g} -> {:.6g} m/yr x cells)",
                                         100.0 * rel, initial_land_u_sum, uSum));
                }

                if (rec.Get(AuditField::AbsMoved) > noise)
                {
                    AddBreak(summary, step, "ground unchanged",
                             std::format("ground moved {:.4g} m3", rec.Get(AuditField::AbsMoved) * cell_m3));
                }

                checkNoIce();
                break;
            }
            case AuditSlot::Uplift:
            {
                const double expected = rec.Get(AuditField::UpliftExpected);
                // The border bedrock follows the coarse level at a known rate, which the expected sum includes.
                const double got = rec.Get(AuditField::DBedLand) + rec.Get(AuditField::DBedBorder);

                if (std::abs(got - expected) > (noise + (1.0e-5 * std::abs(expected))))
                {
                    AddBreak(summary, step, "bedrock gain = U dt + lava",
                             std::format("land and border bedrock gained {:.6g} m3, U dt and lava give {:.6g} m3", got * cell_m3, expected * cell_m3));
                }

                // Basin fill supply is the one import: land sediment gains supply x dt (0 outside filled basins).
                const double supply = rec.Get(AuditField::SupplyExpected);
                const double sedGot = rec.Get(AuditField::DSedLand);

                if (std::abs(sedGot - supply) > (noise + (1.0e-5 * std::abs(supply))))
                {
                    AddBreak(summary, step, "sediment gain = supply dt",
                             std::format("land sediment changed by {:.4g} m3, supply gives {:.4g} m3", sedGot * cell_m3, supply * cell_m3));
                }

                const double offLand = rec.GroundOffLand() - rec.Get(AuditField::DBedBorder);

                if (std::abs(offLand) > noise)
                {
                    AddBreak(summary, step, "ocean and border sediment unchanged",
                             std::format("ocean ground and border sediment changed by {:.4g} m3", offLand * cell_m3));
                }

                checkNoIce();
                break;
            }
            case AuditSlot::Fluvial:
            {
                // Stream power only removes ground; the deposit of what it cuts is the Transport pass.
                if (rec.Get(AuditField::SurfRaised) > 0.0 || rec.Get(AuditField::CreatedLand) > noise)
                {
                    AddBreak(summary, step, "no ground raised",
                             std::format("{:.0f} cells raised, +{:.4g} m3 from nothing, max +{:.3f} m",
                                         rec.Get(AuditField::SurfRaised),
                                         rec.Get(AuditField::CreatedLand) * cell_m3,
                                         rec.Get(AuditField::MaxRaise)));
                }

                checkBedNotRaised();
                checkNoOffLand();
                checkNoIce();
                break;
            }
            case AuditSlot::Diffuse:
            case AuditSlot::Talus:
            {
                checkNoCreation();
                checkBedNotRaised();
                checkNoOffLand();
                checkNoIce();
                break;
            }
            case AuditSlot::Lateral:
            case AuditSlot::Coastal:
            {
                checkNoCreation();
                checkNoIce();
                break;
            }
            case AuditSlot::Glacial:
            {
                checkNoCreation();
                checkBedNotRaised();
                break;
            }
            case AuditSlot::Transport:
            {
                // S1 deposits only what fluvial and lateral removed in the same step and what crossed the border; the
                // rest is exported.
                const double net = rec.GroundAll();
                const double imported = rec.Get(AuditField::ImportExpected);

                if (net > feed_removed + imported + noise)
                {
                    AddBreak(summary, step, "deposit <= eroded + imported",
                             std::format("deposited {:.4g} m3, fluvial and lateral removed {:.4g} m3, {:.4g} m3 crossed the border",
                                         net * cell_m3, feed_removed * cell_m3, imported * cell_m3));
                }

                checkNoOffLand();
                checkNoIce();
                break;
            }
        }
    }

    [[nodiscard]] std::string JsonArray(const std::vector<double>& values)
    {
        std::string out = "[";

        for (size_t i = 0u; i < values.size(); ++i)
        {
            out += std::format("{}{:.6g}", (i == 0u) ? "" : ",", values[i]);
        }

        out += "]";
        return out;
    }

    [[nodiscard]] std::string JsonEscape(std::string_view text)
    {
        std::string out;

        for (const char c : text)
        {
            if (c == '"' || c == '\\')
            {
                out += '\\';
            }

            out += c;
        }

        return out;
    }
}

namespace planet::erosion
{
    std::string_view AuditSlotName(AuditSlot slot)
    {
        switch (slot)
        {
            case AuditSlot::Amplify: return "Amplify";
            case AuditSlot::Uplift: return "Uplift";
            case AuditSlot::Fluvial: return "Fluvial";
            case AuditSlot::Diffuse: return "Diffuse";
            case AuditSlot::Talus: return "Talus";
            case AuditSlot::Lateral: return "Lateral";
            case AuditSlot::Coastal: return "Coastal";
            case AuditSlot::Glacial: return "Glacial";
            case AuditSlot::Transport: return "Transport";
        }

        return "Unknown";
    }

    uint32_t AuditActiveMask(const GraphConfig& cfg)
    {
        uint32_t mask = 1u << static_cast<uint32_t>(AuditSlot::Uplift);
        const auto set = [&mask](AuditSlot slot) { mask |= 1u << static_cast<uint32_t>(slot); };

        if (cfg.EnableAmplify)
        {
            set(AuditSlot::Amplify);
        }

        if (cfg.EnableFluvial)
        {
            set(AuditSlot::Fluvial);
        }

        if (cfg.EnableDiffuse && cfg.DiffuseSubsteps > 0)
        {
            set(AuditSlot::Diffuse);
        }

        if (cfg.EnableTalus && cfg.TalusPasses > 0)
        {
            set(AuditSlot::Talus);
        }

        if (cfg.LateralPasses > 0)
        {
            set(AuditSlot::Lateral);
        }

        if (cfg.CoastalPasses > 0)
        {
            set(AuditSlot::Coastal);
        }

        if (cfg.GlacialPasses > 0)
        {
            set(AuditSlot::Glacial);
        }

        if (cfg.EnableTransport)
        {
            set(AuditSlot::Transport);
        }

        return mask;
    }

    int64_t CheckAuditLedger(std::span<const float> ledger,
                             const GraphConfig& cfg,
                             const RunOptions& options,
                             const PatchData& patch,
                             double initial_land_u_sum,
                             double max_abs_height_m,
                             const std::filesystem::path& json_path)
    {
        const uint32_t mask = AuditActiveMask(cfg);
        const int32_t steps = options.Steps;
        const double cellCount = static_cast<double>(cfg.CellCount);
        const double cellM3 = patch.DxM * patch.DxM;
        const double cellFloorM = CellFloorM(max_abs_height_m);
        const size_t rowStride = static_cast<size_t>(k_AuditSlotCount) * k_AuditFieldCount;
        std::vector<SlotSummary> summaries;

        for (uint32_t s = 0u; s < k_AuditSlotCount; ++s)
        {
            if (((mask >> s) & 1u) == 0u)
            {
                continue;
            }

            SlotSummary summary{ .Slot = static_cast<AuditSlot>(s) };
            const int32_t firstRow = (summary.Slot == AuditSlot::Amplify) ? 0 : 1;
            const int32_t lastRow = (summary.Slot == AuditSlot::Amplify) ? 0 : steps;

            for (int32_t row = firstRow; row <= lastRow; ++row)
            {
                const size_t offset = (static_cast<size_t>(row) * rowStride) + (static_cast<size_t>(s) * k_AuditFieldCount);

                if (offset + k_AuditFieldCount > ledger.size())
                {
                    break;
                }

                const Record rec{ .Values = ledger.subspan(offset, k_AuditFieldCount) };

                for (uint32_t f = 0u; f < k_AuditFieldCount; ++f)
                {
                    const AuditField field = static_cast<AuditField>(f);
                    const double v = rec.Get(field);
                    summary.Totals[f] = IsMaxField(field) ? std::max(summary.Totals[f], v) : (summary.Totals[f] + v);
                }

                summary.SeriesGroundLand.push_back(rec.GroundLand() * cellM3);
                summary.SeriesCreated.push_back(rec.Get(AuditField::CreatedLand) * cellM3);
                summary.SeriesOffLand.push_back(rec.GroundOffLand() * cellM3);
                summary.SeriesIce.push_back(rec.IceAll() * cellM3);
                summary.SeriesMaxRaise.push_back(rec.Get(AuditField::MaxRaise));

                double feedRemoved = 0.0;

                if (summary.Slot == AuditSlot::Transport)
                {
                    for (const AuditSlot feed : { AuditSlot::Fluvial, AuditSlot::Lateral })
                    {
                        const size_t feedOffset = (static_cast<size_t>(row) * rowStride) +
                                                  (static_cast<size_t>(feed) * k_AuditFieldCount);
                        const Record feedRec{ .Values = ledger.subspan(feedOffset, k_AuditFieldCount) };
                        feedRemoved += feedRec.Get(AuditField::RemovedLand);
                    }
                }

                double iterations = 1.0;

                if (summary.Slot == AuditSlot::Diffuse)
                {
                    iterations = static_cast<double>(std::max(cfg.DiffuseSubsteps, 1));
                }
                else if (summary.Slot == AuditSlot::Talus)
                {
                    iterations = static_cast<double>(std::max(cfg.TalusPasses, 1));
                }
                else if (summary.Slot == AuditSlot::Lateral)
                {
                    iterations = static_cast<double>(std::max(cfg.LateralPasses, 1));
                }
                else if (summary.Slot == AuditSlot::Coastal)
                {
                    iterations = static_cast<double>(std::max(cfg.CoastalPasses, 1));
                }
                else if (summary.Slot == AuditSlot::Glacial)
                {
                    iterations = static_cast<double>(std::max(cfg.GlacialPasses, 1));
                }

                CheckRecord(summary, rec, row, cellCount, cellM3, initial_land_u_sum, feedRemoved,
                            iterations, cellFloorM);
            }

            summaries.push_back(std::move(summary));
        }

        int64_t totalBreaks = 0;
        std::cout << std::format("PlanetErosionPatch: audit ({}x{}, {} steps, volumes in km3; land = interior cells above the sea)\n",
                                 cfg.Width, cfg.Height, steps);

        for (const SlotSummary& sm : summaries)
        {
            const auto total = [&sm](AuditField field) { return sm.Totals[static_cast<size_t>(field)]; };
            const double toKm3 = cellM3 * 1.0e-9;
            const double groundOff = total(AuditField::DBedOcean) + total(AuditField::DSedOcean) +
                                     total(AuditField::DBedBorder) + total(AuditField::DSedBorder);
            const double iceAll = total(AuditField::DIceLand) + total(AuditField::DIceOcean) + total(AuditField::DIceBorder);
            totalBreaks += sm.BreakCount;

            std::cout << std::format(
                "  {:<8} land bed {:+10.3f} sed {:+10.3f} | created {:9.3f} removed {:9.3f} | net {:+9.3f} (border ring {:+9.3f}, "
                "ocean ring {:+9.3f}) | off-land {:+7.3f} | ice {:+8.3f} | breaks {}\n",
                AuditSlotName(sm.Slot),
                total(AuditField::DBedLand) * toKm3,
                total(AuditField::DSedLand) * toKm3,
                total(AuditField::CreatedLand) * toKm3,
                total(AuditField::RemovedLand) * toKm3,
                (total(AuditField::DBedLand) + total(AuditField::DSedLand)) * toKm3,
                total(AuditField::DGroundBorderRing) * toKm3,
                total(AuditField::DGroundOceanRing) * toKm3,
                groundOff * toKm3,
                iceAll * toKm3,
                sm.BreakCount);

            if (sm.Slot == AuditSlot::Transport)
            {
                double feed = 0.0;

                for (const SlotSummary& other : summaries)
                {
                    if (other.Slot == AuditSlot::Fluvial || other.Slot == AuditSlot::Lateral)
                    {
                        feed += other.Totals[static_cast<size_t>(AuditField::RemovedLand)];
                    }
                }

                const double net = total(AuditField::DBedLand) + total(AuditField::DSedLand);
                // The rest leaves through ocean and border cells, less the gather lag (the convergence line).
                std::cout << std::format("           sediment: eroded {:.3f}, deposited {:.3f} ({:.1f} %), rest {:.3f}\n",
                                         feed * toKm3, net * toKm3, 100.0 * net / std::max(feed, 1.0e-30),
                                         (feed - net) * toKm3);
            }

            if (sm.Slot == AuditSlot::Uplift && total(AuditField::LavaExpected) > 0.0)
            {
                std::cout << std::format("           lava: {:.3f}\n", total(AuditField::LavaExpected) * toKm3);
            }

            if (sm.FirstBreak.has_value())
            {
                std::cout << std::format("           first break: step {}, {}: {}\n",
                                         sm.FirstBreak->Step, sm.FirstBreak->Rule, sm.FirstBreak->Detail);
            }
        }

        std::string json = "{\n  \"cell_m2\": " + std::format("{:.6g}", cellM3) + ",\n";
        json += std::format("  \"steps\": {},\n  \"initial_land_u_sum\": {:.9g},\n  \"total_breaks\": {},\n  \"passes\": [\n",
                            steps, initial_land_u_sum, totalBreaks);

        for (size_t i = 0u; i < summaries.size(); ++i)
        {
            const SlotSummary& sm = summaries[i];
            const auto total = [&sm](AuditField field) { return sm.Totals[static_cast<size_t>(field)]; };
            json += "    {\n";
            json += std::format("      \"pass\": \"{}\",\n", AuditSlotName(sm.Slot));
            json += std::format("      \"breaks\": {},\n", sm.BreakCount);

            if (sm.FirstBreak.has_value())
            {
                json += std::format("      \"first_break\": {{ \"step\": {}, \"rule\": \"{}\", \"detail\": \"{}\" }},\n",
                                    sm.FirstBreak->Step, JsonEscape(sm.FirstBreak->Rule), JsonEscape(sm.FirstBreak->Detail));
            }

            json += std::format(
                "      \"totals_m3\": {{ \"bed_land\": {:.6g}, \"sed_land\": {:.6g}, \"ice_land\": {:.6g}, "
                "\"bed_ocean\": {:.6g}, \"sed_ocean\": {:.6g}, \"bed_border\": {:.6g}, \"sed_border\": {:.6g}, "
                "\"created_land\": {:.6g}, \"removed_land\": {:.6g}, \"abs_moved\": {:.6g}, \"uplift_expected\": {:.6g}, \"lava\": {:.6g}, "
                "\"ground_border_ring\": {:.6g}, \"ground_ocean_ring\": {:.6g} }},\n",
                total(AuditField::DBedLand) * cellM3, total(AuditField::DSedLand) * cellM3, total(AuditField::DIceLand) * cellM3,
                total(AuditField::DBedOcean) * cellM3, total(AuditField::DSedOcean) * cellM3,
                total(AuditField::DBedBorder) * cellM3, total(AuditField::DSedBorder) * cellM3,
                total(AuditField::CreatedLand) * cellM3, total(AuditField::RemovedLand) * cellM3,
                total(AuditField::AbsMoved) * cellM3, total(AuditField::UpliftExpected) * cellM3, total(AuditField::LavaExpected) * cellM3,
                total(AuditField::DGroundBorderRing) * cellM3, total(AuditField::DGroundOceanRing) * cellM3);
            json += std::format("      \"max_raise_m\": {:.6g}, \"max_lower_m\": {:.6g}, \"max_bed_raise_m\": {:.6g},\n",
                                total(AuditField::MaxRaise), total(AuditField::MaxLower), total(AuditField::MaxBedRaise));
            json += "      \"per_step_m3\": { \"ground_land\": " + JsonArray(sm.SeriesGroundLand) +
                    ", \"created_land\": " + JsonArray(sm.SeriesCreated) +
                    ", \"ground_off_land\": " + JsonArray(sm.SeriesOffLand) +
                    ", \"ice\": " + JsonArray(sm.SeriesIce) + " },\n";
            // The largest rise of one cell in each step. The totals balance even when one cell takes a whole river.
            json += "      \"per_step_max_raise_m\": " + JsonArray(sm.SeriesMaxRaise) + "\n";
            json += (i + 1u < summaries.size()) ? "    },\n" : "    }\n";
        }

        json += "  ]\n}\n";

        std::ofstream file{ json_path, std::ios::binary | std::ios::trunc };

        if (!file)
        {
            std::cerr << std::format("PlanetErosionPatch: cannot write '{}'\n", json_path.string());
        }
        else
        {
            file << json;
        }

        return totalBreaks;
    }
}
