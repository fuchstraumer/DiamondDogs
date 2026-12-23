#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_LEDGER_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_LEDGER_HPP
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

namespace planet::erosion
{
    struct RunOptions;
    struct PatchData;
    struct GraphConfig;

    // The passes that the --audit ledger measures. Keep in step with k_AuditSlots in Erosion/Audit.slang.
    enum class AuditSlot : uint32_t
    {
        Amplify = 0,
        Uplift = 1,
        Fluvial = 2,
        Diffuse = 3,
        Talus = 4,
        Lateral = 5,
        Coastal = 6,
        Glacial = 7,
        Transport = 8,
    };

    constexpr uint32_t k_AuditSlotCount = 9u;

    // The fields of one (row, slot) record. Keep in step with the k_Aud constants in Erosion/Audit.slang.
    enum class AuditField : uint32_t
    {
        DBedLand = 0,
        DSedLand = 1,
        DIceLand = 2,
        DBedOcean = 3,
        DSedOcean = 4,
        DIceOcean = 5,
        DBedBorder = 6,
        DSedBorder = 7,
        DIceBorder = 8,
        AbsMoved = 9,
        UpliftExpected = 10,
        SumULand = 11,
        CreatedLand = 12,
        RemovedLand = 13,
        NegSed = 14,
        NegIce = 15,
        NonFinite = 16,
        BedRaised = 17,
        SurfRaised = 18,
        MaxRaise = 19,
        MaxLower = 20,
        MaxBedRaise = 21,
        LandCells = 22,
        WorstNegSed = 23,
        DGroundBorderRing = 24,
        DGroundOceanRing = 25,
        SupplyExpected = 26,
        // sediment that enters across the patch border (SedSourceM3Yr)
        ImportExpected = 27,
        // new lava, part of UpliftExpected
        LavaExpected = 28,
    };

    constexpr uint32_t k_AuditFieldCount = 29u;

    [[nodiscard]] std::string_view AuditSlotName(AuditSlot slot);

    // Bit per slot that the graph measures, from the graph configuration.
    [[nodiscard]] uint32_t AuditActiveMask(const GraphConfig& cfg);

    // Checks every (step, slot) record of the ledger against the contract of its pass, prints the totals and the first
    // break of each pass, and writes audit.json. ledger holds (steps + 1) x k_AuditSlotCount x k_AuditFieldCount floats;
    // row 0 is the amplify pre-pass, row s is step s. max_abs_height_m sets the float rounding floor. Returns the number of
    // contract breaks.
    int64_t CheckAuditLedger(std::span<const float> ledger,
                             const GraphConfig& cfg,
                             const RunOptions& options,
                             const PatchData& patch,
                             double initial_land_u_sum,
                             double max_abs_height_m,
                             const std::filesystem::path& json_path);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_LEDGER_HPP
