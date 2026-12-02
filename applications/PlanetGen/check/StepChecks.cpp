#include "StepChecks.hpp"
#include "CheckHarness.hpp"
#include "CommandBuffer.hpp"
#include "GpuBuffers.hpp"
#include "OwnersPacking.hpp"
#include "PlanetGpuErrors.hpp"
#include "PlanetMath.hpp"
#include "PlanetSession.hpp"
#include "PlanetShaders.hpp"
#include "PlanetStep.hpp"
#include "ReferenceSet.hpp"
#include "StepState.hpp"
#include "math/MathStorage.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace planet
{
    namespace
    {
        constexpr std::array<std::string_view, 38> k_AllEntryPoints
        {
            "MapProbeCS", "OwnersCS", "CountVotesCS", "SwapToMajorityCS", "FillGapsCS", "RemoveSubductedCS",
            "DetectCollisionsCS", "SelectCollisionPairCS", "BkeTileInitAndLocalUnionCS", "BkeStitchSeamsCS", "BkeFlattenCS",
            "MarkTerraneSeedsCS", "CountTerraneCS", "DecideTransferCS", "TransferTerraneDirectCS", "ClearSourceTerraneCS",
            "ComputeSutureCapSpreadCS", "NearestSuturePointCS", "EscapeHistogramCS", "EscapePrefixSumCS", "ApplyEscapeAndSurgeCS",
            "RefreshOwnersAfterCollisionCS",
            "CountLiveCellsCS", "OffsetLiveCellsCS", "ScatterLiveCellsCS",
            "CountFrontPointsCS", "OffsetFrontPointsCS", "ScatterFrontPointsCS", "SortFrontPointsCS",
            "NearestFrontPointCS", "BuildFrontTileCapsCS", "FrontDistanceAndUpliftCS", "SumPullCS", "UpliftCS",
            "JfaSeedFrontsCS", "JfaStepCS", "FrontUpliftFromJfaCS",
            "ApplyMantlePlumesCS",
        };

        constexpr std::array<NamedCheck, 13> k_AllChecks
        {
            NamedCheck{ "map", CheckMap },
            NamedCheck{ "owners", CheckOwners },
            NamedCheck{ "front", CheckFront },
            NamedCheck{ "crust", CheckCrust },
            NamedCheck{ "live", CheckLiveCells },
            NamedCheck{ "distance", CheckFrontDistance },
            NamedCheck{ "uplift", CheckUplift },
            NamedCheck{ "torque", CheckTorqueSums },
            NamedCheck{ "chain", CheckChain },
            NamedCheck{ "healpix", RunHealpixCheck },
            NamedCheck{ "collide", RunCollideCheck },
            NamedCheck{ "plumes", RunPlumesCheck },
            NamedCheck{ "front-jfa", RunFrontJfaCheck },
        };

        // NearestFrontPointCS and UpliftCS run this many threads to a group on the live cell list
        constexpr uint32_t k_ListGroupSize = 64u;
        // FrontPoints holds one float4 per slot: x, y, z, and the point index in w
        constexpr size_t k_FrontPointWords = 4u;
        constexpr size_t k_FrontPointIndexWord = 3u;
        constexpr int64_t k_AllowedFrontPointTies = 10;

        struct FrontPointTally
        {
            int64_t Wrong{ 0 };
            int64_t Ties{ 0 };
            int64_t DistanceBad{ 0 };
        };

        [[nodiscard]] int64_t VerifyPlateCaps(std::span<const math::Float4> centres,
                                              std::span<const float> spreads,
                                              const HostLiveList& expected,
                                              int32_t point_count,
                                              int32_t plate_count,
                                              double& largest_spread);
    }

    std::span<const std::string_view> AllCheckEntryPoints() noexcept
    {
        return k_AllEntryPoints;
    }

    std::span<const NamedCheck> AllChecks() noexcept
    {
        return k_AllChecks;
    }

    bool CheckLiveCells(CheckContext& context)
    {
        constexpr std::array<std::string_view, 3> k_EntryPoints
        {
            "CountLiveCellsCS", "OffsetLiveCellsCS", "ScatterLiveCellsCS",
        };
        const int32_t pointCount = context.Reference.PointCount();
        const int32_t plateCount = context.Reference.PlateCount();
        const size_t points = static_cast<size_t>(pointCount);
        const size_t plates = static_cast<size_t>(plateCount);
        const PlanetGpuResult<std::unique_ptr<PlanetShaders>> shaders =
            context.Session.CreateShaders(context.CrustFlags, k_EntryPoints);
        const std::optional<HostLiveList> expected = BuildHostLiveList(context.Reference, "p3_ref_alive");

        if (!shaders.has_value() || !expected.has_value())
        {
            return false;
        }

        const CrustFlagStorage storage = (*shaders)->CrustFlags();
        const StepSize size{ static_cast<uint32_t>(pointCount), static_cast<uint32_t>(plateCount) };
        const size_t plateWords = plates * sizeof(uint32_t);
        const std::array<ZeroBufferSpec, 10> zeroed
        {
            ZeroBufferSpec{ "PlateCapCenters", plates * 4u * sizeof(float), true },
            ZeroBufferSpec{ "PlateCapSpread", plateWords, true },
            ZeroBufferSpec{ "PlateContinentalCount", plateWords, false },
            ZeroBufferSpec{ "PlateCounters", plates * 4u * sizeof(int32_t), true },
            ZeroBufferSpec{ "PlatePositionHigh", plates * 4u * sizeof(int32_t), true },
            ZeroBufferSpec{ "PlateLiveCursor", plateWords, false },
            ZeroBufferSpec{ "PlateLiveOffset", (plates + 1u) * sizeof(uint32_t), true },
            ZeroBufferSpec{ "LiveDispatch", 3u * sizeof(uint32_t), true },
            ZeroBufferSpec{ "LiveGroupCounts", LiveGroupCount(size) * sizeof(uint32_t), false },
            ZeroBufferSpec{ "LiveCell", plates * points * sizeof(uint32_t), true },
        };
        GpuBuffers buffers(context.Session.Resources());

        if (!AddParamsUniform(buffers, **shaders, "CountLiveCellsCS", size) ||
            !AddCrustFlagsBuffer(buffers, context.Reference, storage, "p3_ref_alive", "p3_ref_continental", false) ||
            !AddZeroedBuffers(buffers, zeroed))
        {
            return false;
        }

        const uint32_t liveThreads = LiveGroupCount(size) * k_LiveGroupSize;
        const std::array<DispatchStage, 3> stages
        {
            DispatchStage{ "CountLiveCellsCS", liveThreads },
            DispatchStage{ "OffsetLiveCellsCS", 1u },
            DispatchStage{ "ScatterLiveCellsCS", liveThreads },
        };

        if (!RunDispatches(context.Session, **shaders, buffers, stages))
        {
            return false;
        }

        const PlanetGpuResult<std::vector<math::Float4>> centres = buffers.ReadFloat4s("PlateCapCenters");
        const PlanetGpuResult<std::vector<float>> spreads = buffers.ReadFloats("PlateCapSpread");
        const PlanetGpuResult<std::vector<uint32_t>> counts = buffers.ReadWords("PlateCounters");
        const PlanetGpuResult<std::vector<uint32_t>> offsets = buffers.ReadWords("PlateLiveOffset");
        const PlanetGpuResult<std::vector<uint32_t>> dispatch = buffers.ReadWords("LiveDispatch");
        const PlanetGpuResult<std::vector<uint32_t>> list = buffers.ReadWords("LiveCell");

        if (!centres.has_value() || !spreads.has_value() || !counts.has_value() ||
            !offsets.has_value() || !dispatch.has_value() || !list.has_value())
        {
            return false;
        }

        double largestSpread = 0.0;
        const int64_t capsWrong = VerifyPlateCaps(*centres, *spreads, *expected, pointCount, plateCount, largestSpread);
        std::println("live: plate caps {} wrong, largest spread {:.4f} (1 - cos of the cap radius)",
                     capsWrong, largestSpread);

        const uint32_t total = static_cast<uint32_t>(expected->Cells.size());
        const std::array<uint32_t, 3> expectedDispatch{ DivRoundUp(total, k_ListGroupSize), 1u, 1u };
        int64_t countsWrong = 0;
        int64_t platesWrong = 0;

        for (int32_t plate = 0; plate < plateCount; ++plate)
        {
            const size_t plateIndex = static_cast<size_t>(plate);
            const uint32_t begin = expected->Offsets[plateIndex];
            const uint32_t end = expected->Offsets[plateIndex + 1u];
            // plateCellCount is at .w component of the PlateCounters buffer, instead of being a single scalar buffer
            countsWrong += (*counts)[(plateIndex * 4) + 3] != end - begin ? 1 : 0;

            if ((*offsets)[plateIndex] != begin)
            {
                ++platesWrong;
                continue;
            }

            std::vector<uint32_t> actual(list->begin() + begin, list->begin() + end);
            std::ranges::sort(actual);
            platesWrong += std::ranges::equal(actual, std::span{ expected->Cells }.subspan(begin, end - begin)) ? 0 : 1;
        }

        const bool totalRight = (*offsets)[plates] == total;
        const bool dispatchRight = std::ranges::equal(*dispatch, expectedDispatch);
        std::println("live: {} live cells on {} plates, {} counts wrong, {} plate ranges wrong, total {}, dispatch {} {} {} ({})",
                     total, plates, countsWrong, platesWrong, totalRight ? "right" : "wrong",
                     (*dispatch)[0], (*dispatch)[1], (*dispatch)[2], dispatchRight ? "right" : "wrong");
        return countsWrong == 0 && platesWrong == 0 && totalRight && dispatchRight && capsWrong == 0;
    }

    bool CheckFrontDistance(CheckContext& context)
    {
        constexpr std::array<std::string_view, 4> k_EntryPoints
        {
            "CountFrontPointsCS", "OffsetFrontPointsCS", "ScatterFrontPointsCS", "NearestFrontPointCS",
        };
        const int32_t pointCount = context.Reference.PointCount();
        const int32_t plateCount = context.Reference.PlateCount();
        const size_t points = static_cast<size_t>(pointCount);
        const size_t plates = static_cast<size_t>(plateCount);
        const size_t cellCount = plates * points;
        const PlanetGpuResult<std::unique_ptr<PlanetShaders>> shaders =
            context.Session.CreateShaders(context.CrustFlags, k_EntryPoints);
        const std::optional<std::vector<math::Float3x3>> rotations = context.Reference.Float3x3s("rotation");
        const std::optional<std::vector<uint32_t>> subduction = context.Reference.Words("front_subduction");
        const std::optional<std::vector<int32_t>> plateOnTop = context.Reference.Ints("p3_plate");
        const std::optional<std::vector<int32_t>> expectedFrontPoint = context.Reference.Ints("p4_cell_front_point");
        const std::optional<std::vector<float>> expectedDistance = context.Reference.Floats("p4_cell_distance");
        const std::optional<HostLiveList> live = BuildHostLiveList(context.Reference, "p3_ref_alive");

        if (!shaders.has_value() || !rotations.has_value() || !subduction.has_value() || !plateOnTop.has_value() ||
            !expectedFrontPoint.has_value() || !expectedDistance.has_value() || !live.has_value())
        {
            return false;
        }

        const CrustFlagStorage storage = (*shaders)->CrustFlags();
        const StepSize size{ static_cast<uint32_t>(pointCount), static_cast<uint32_t>(plateCount) };
        const size_t plateWords = plates * sizeof(uint32_t);
        const std::array<ZeroBufferSpec, 6> zeroed
        {
            ZeroBufferSpec{ "PlateFrontPointCount", plateWords, true },
            ZeroBufferSpec{ "PlateFrontPointCursor", plateWords, false },
            ZeroBufferSpec{ "PlateFrontPointOffset", (plates + 1u) * sizeof(uint32_t), true },
            ZeroBufferSpec{ "FrontTileDispatch", 3u * sizeof(uint32_t), false },
            ZeroBufferSpec{ "FrontPoints", points * k_FrontPointWords * sizeof(uint32_t), true },
            ZeroBufferSpec{ "CellFronts", cellCount * 2u * sizeof(int32_t), true },
        };
        GpuBuffers buffers(context.Session.Resources());

        if (!AddParamsUniform(buffers, **shaders, "CountFrontPointsCS", size) ||
            !AddRotationsBuffer(buffers, context.Reference) ||
            !AddFrontDataBuffer(buffers, context.Reference, "", "", "", "front_subduction", false) ||
            !AddOwnersBuffer(buffers, context.Reference, "p3_plate", "", "", "", false) ||
            !AddCrustFlagsBuffer(buffers, context.Reference, storage, "p3_ref_alive", "p3_ref_continental", false) ||
            !AddHostLiveList(buffers, *live) ||
            !AddZeroedBuffers(buffers, zeroed))
        {
            return false;
        }

        const uint32_t liveCount = static_cast<uint32_t>(live->Cells.size());
        const std::array<DispatchStage, 4> stages
        {
            DispatchStage{ "CountFrontPointsCS", size.PointCount },
            DispatchStage{ "OffsetFrontPointsCS", 1u },
            DispatchStage{ "ScatterFrontPointsCS", size.PointCount },
            DispatchStage{ "NearestFrontPointCS", liveCount },
        };

        if (!RunDispatches(context.Session, **shaders, buffers, stages))
        {
            return false;
        }

        const PlanetGpuResult<std::vector<uint32_t>> counts = buffers.ReadWords("PlateFrontPointCount");
        const PlanetGpuResult<std::vector<uint32_t>> offsets = buffers.ReadWords("PlateFrontPointOffset");
        const PlanetGpuResult<std::vector<uint32_t>> frontPointWords = buffers.ReadWords("FrontPoints");
        const PlanetGpuResult<std::vector<int32_t>> cellFronts = buffers.ReadInts("CellFronts");

        if (!counts.has_value() || !offsets.has_value() || !frontPointWords.has_value() ||
            !cellFronts.has_value() || cellFronts->size() != cellCount * 2u)
        {
            return false;
        }

        std::vector<std::vector<int32_t>> expectedLists(plates);

        for (int32_t point = 0; point < pointCount; ++point)
        {
            const size_t pointIndex = static_cast<size_t>(point);

            if ((*subduction)[pointIndex] == 1u)
            {
                expectedLists[static_cast<size_t>((*plateOnTop)[pointIndex])].push_back(point);
            }
        }

        std::vector<int32_t> frontPoints(points);

        for (int32_t slot = 0; slot < pointCount; ++slot)
        {
            const size_t slotIndex = static_cast<size_t>(slot);
            frontPoints[slotIndex] =
                static_cast<int32_t>((*frontPointWords)[slotIndex * k_FrontPointWords + k_FrontPointIndexWord]);
        }

        int64_t listsWrong = 0;
        uint32_t expectedOffset = 0u;

        for (int32_t plate = 0; plate < plateCount; ++plate)
        {
            const size_t plateIndex = static_cast<size_t>(plate);
            const std::vector<int32_t>& expected = expectedLists[plateIndex];
            const uint32_t expectedCount = static_cast<uint32_t>(expected.size());

            if ((*counts)[plateIndex] != expectedCount || (*offsets)[plateIndex] != expectedOffset)
            {
                ++listsWrong;
                expectedOffset += expectedCount;
                continue;
            }

            std::vector<int32_t> actual(
                frontPoints.begin() + expectedOffset,
                frontPoints.begin() + expectedOffset + expectedCount);
            std::ranges::sort(actual);

            if (actual != expected)
            {
                ++listsWrong;
            }

            expectedOffset += expectedCount;
        }

        if ((*offsets)[plates] != expectedOffset)
        {
            ++listsWrong;
        }

        std::println("distance: {} front points on {} plates, {} plate lists wrong", expectedOffset, plates, listsWrong);

        const double spacingKm = PointSpacingRadians(pointCount) * k_PlanetRadiusKm;
        const int64_t totalCells = static_cast<int64_t>(cellCount);
        FrontPointTally tally;

        for (int64_t flat = 0; flat < totalCells; ++flat)
        {
            const size_t flatIndex = static_cast<size_t>(flat);

            if (live->Alive[flatIndex] == 0u)
            {
                continue;
            }

            const int32_t expected = (*expectedFrontPoint)[flatIndex];
            const int32_t actual = (*cellFronts)[flatIndex * 2u];
            const float expectedKm = (*expectedDistance)[flatIndex];
            const float actualKm = std::bit_cast<float>((*cellFronts)[flatIndex * 2u + 1u]);
            const double allowedKm = std::max(0.01 * spacingKm, 1.0e-4 * static_cast<double>(expectedKm));

            if (actual != expected && (actual < 0 || expected < 0))
            {
                ++tally.Wrong;
                continue;
            }

            if (actual != expected)
            {
                const int32_t plate = static_cast<int32_t>(flat / pointCount);
                const int32_t cell = static_cast<int32_t>(flat % pointCount);
                const Double3 world = CellInWorld(*rotations, plate, cell, pointCount);
                const double toActual = ChordKilometers(world, LatticePointDouble(actual, pointCount));
                const double toExpected = ChordKilometers(world, LatticePointDouble(expected, pointCount));
                const bool tie = std::fabs(toActual - toExpected) <= 0.01 * spacingKm;
                tally.Ties += tie ? 1 : 0;
                tally.Wrong += tie ? 0 : 1;
            }

            if (!(actualKm == expectedKm) &&
                !(std::fabs(static_cast<double>(actualKm) - static_cast<double>(expectedKm)) <= allowedKm))
            {
                ++tally.DistanceBad;
            }
        }

        std::println("distance: {} live cells, {} take another front point ({} near ties, {} wrong), {} distances outside the tolerance",
                     liveCount, tally.Ties + tally.Wrong, tally.Ties, tally.Wrong, tally.DistanceBad);
        return listsWrong == 0 && tally.Wrong == 0 && tally.Ties < k_AllowedFrontPointTies && tally.DistanceBad == 0;
    }

    bool CheckUplift(CheckContext& context)
    {
        constexpr std::array<std::string_view, 1> k_EntryPoints{ "UpliftCS" };
        const PlanetGpuResult<std::unique_ptr<PlanetShaders>> shaders =
            context.Session.CreateShaders(context.CrustFlags, k_EntryPoints);
        const std::optional<HostLiveList> live = BuildHostLiveList(context.Reference, "p3_ref_alive");

        if (!shaders.has_value() || !live.has_value())
        {
            return false;
        }

        const CrustFlagStorage storage = (*shaders)->CrustFlags();
        const StepSize size
        {
            static_cast<uint32_t>(context.Reference.PointCount()),
            static_cast<uint32_t>(context.Reference.PlateCount()),
        };
        GpuBuffers buffers(context.Session.Resources());

        if (!AddParamsUniform(buffers, **shaders, "UpliftCS", size) ||
            !AddTimeUniform(buffers, **shaders, "UpliftCS", "UpliftConstants", context.Reference.Time()) ||
            !AddDefaultShapingUniform(buffers) ||
            !AddCellFrontsBuffer(buffers, context.Reference, "p4_cell_front_point", "p4_cell_distance", false) ||
            !AddFrontDataBuffer(buffers, context.Reference, "front_strength", "", "", "", false) ||
            !AddCrustFlagsBuffer(buffers, context.Reference, storage, "p3_ref_alive", "p3_ref_continental", true) ||
            !AddCrustStateBuffer(buffers, context.Reference, "p3_ref_relief", "p3_ref_birth", "p3_ref_orogeny_time", "p3_ref_orogeny", true) ||
            !AddHostLiveList(buffers, *live))
        {
            return false;
        }

        const std::array<DispatchStage, 1> stages
        {
            DispatchStage{ "UpliftCS", static_cast<uint32_t>(live->Cells.size()) },
        };

        if (!RunDispatches(context.Session, **shaders, buffers, stages))
        {
            return false;
        }

        bool passed = true;
        passed = CompareCrustFlags("uplift", buffers, context.Reference, storage, "", "p5_ref_continental", live->Alive) && passed;
        passed = CompareCrustState("uplift", buffers, context.Reference, "p5_ref_relief", "", "p5_ref_orogeny_time", "p5_ref_orogeny", live->Alive, 1.0e-5f, 1.0e-4f) && passed;
        return passed;
    }

    bool CheckTorqueSums(CheckContext& context)
    {
        constexpr std::array<std::string_view, 2> k_EntryPoints{ "CountLiveCellsCS", "SumPullCS" };
        const PlanetGpuResult<std::unique_ptr<PlanetShaders>> shaders =
            context.Session.CreateShaders(context.CrustFlags, k_EntryPoints);

        if (!shaders.has_value())
        {
            return false;
        }

        const int32_t pointCount = context.Reference.PointCount();
        const int32_t plateCount = context.Reference.PlateCount();
        const size_t plates = static_cast<size_t>(plateCount);
        const CrustFlagStorage storage = (*shaders)->CrustFlags();
        const StepSize size{ static_cast<uint32_t>(pointCount), static_cast<uint32_t>(plateCount) };
        const std::array<ZeroBufferSpec, 7> zeroed
        {
            ZeroBufferSpec{ "PlateCapCenters", plates * 4u * sizeof(float), false },
            ZeroBufferSpec{ "PlateCapSpread", plates * sizeof(uint32_t), false },
            ZeroBufferSpec{ "LiveGroupCounts", LiveGroupCount(size) * sizeof(uint32_t), false },
            ZeroBufferSpec{ "PlateContinentalCount", plates * sizeof(uint32_t), true },
            ZeroBufferSpec{ "PlateCounters", plates * 4u * sizeof(int32_t), true },
            ZeroBufferSpec{ "PlatePositionHigh", plates * 4u * sizeof(int32_t), true },
            ZeroBufferSpec{ "PlatePull", plates * 3u * sizeof(int32_t), true },
        };
        GpuBuffers buffers(context.Session.Resources());

        if (!AddParamsUniform(buffers, **shaders, "CountLiveCellsCS", size) ||
            !AddRotationsBuffer(buffers, context.Reference) ||
            !AddFrontDataBuffer(buffers, context.Reference, "", "front_speed", "front_slab_age", "front_subduction", false) ||
            !AddOwnersBuffer(buffers, context.Reference, "", "", "front_second_plate", "", false) ||
            !AddCrustFlagsBuffer(buffers, context.Reference, storage, "p3_ref_alive", "p3_ref_continental", false) ||
            !AddZeroedBuffers(buffers, zeroed))
        {
            return false;
        }

        const uint32_t liveThreads = LiveGroupCount(size) * k_LiveGroupSize;
        const std::array<DispatchStage, 2> stages
        {
            DispatchStage{ "CountLiveCellsCS", liveThreads },
            DispatchStage{ "SumPullCS", size.PointCount },
        };

        if (!RunDispatches(context.Session, **shaders, buffers, stages))
        {
            return false;
        }

        return CompareTorqueSums("torque", buffers, context.Reference);
    }

    bool CheckChain(CheckContext& context)
    {
        const int32_t pointCount = context.Reference.PointCount();
        const int32_t plateCount = context.Reference.PlateCount();
        const PlanetGpuResult<std::unique_ptr<PlanetShaders>> shaders =
            context.Session.CreateShaders(context.CrustFlags, k_StepEntryPoints);

        if (!shaders.has_value())
        {
            return false;
        }

        GpuBuffers buffers(context.Session.Resources());

        if (!AddStepBuffers(buffers, **shaders, context.Reference, StepReadback::Outputs))
        {
            return false;
        }

        const StepSize size{ static_cast<uint32_t>(pointCount), static_cast<uint32_t>(plateCount) };
        const PlanetGpuResult<std::unique_ptr<PlanetStep>> step = PlanetStep::Create(**shaders, buffers, size);

        if (!step.has_value())
        {
            return false;
        }

        rhi::CommandBuffer commandBuffer = context.Session.BeginCommands();

        // Run the full step twice with a reset before each so a missed reset buffer shows up as a mismatch
        for (int32_t run = 0; run < 2; ++run)
        {
            if ((*step)->RecordReset(commandBuffer) != PlanetGpuError::Success)
            {
                context.Session.DiscardCommands(commandBuffer);
                return false;
            }

            (*step)->RecordStep(commandBuffer);
        }

        buffers.RecordReadbackCopies(commandBuffer);

        if (!context.Session.SubmitAndWait(commandBuffer))
        {
            return false;
        }

        const std::optional<std::vector<uint8_t>> alive = context.Reference.Bytes("p3_ref_alive");

        if (!alive.has_value())
        {
            return false;
        }

        const CrustFlagStorage storage = (*shaders)->CrustFlags();
        const int64_t allowedOwners = std::max<int64_t>(pointCount / 10000, 1);
        bool passed = true;
        passed = CompareOwnersXY("chain", buffers, context.Reference, "p3_plate", "p3_cell", allowedOwners) && passed;
        passed = CompareFrontData("chain", buffers, context.Reference, false) && passed;
        passed = CompareCrustFlags("chain", buffers, context.Reference, storage, "p3_ref_alive", "", {}) && passed;
        passed = CompareCrustFlags("chain", buffers, context.Reference, storage, "", "p5_ref_continental", *alive) && passed;
        passed = CompareCrustState("chain", buffers, context.Reference, "", "p3_ref_birth", "", "", {}, 0.0f, 0.0f) && passed;
        passed = CompareCrustState("chain", buffers, context.Reference, "p5_ref_relief", "", "p5_ref_orogeny_time", "p5_ref_orogeny", *alive, 1.0e-5f, 1.0e-4f) && passed;

        const PlanetGpuResult<std::vector<int32_t>> cellFronts = buffers.ReadInts("CellFronts");
        const std::optional<std::vector<int32_t>> expectedFrontPoint = context.Reference.Ints("p4_cell_front_point");

        if (!cellFronts.has_value() || !expectedFrontPoint.has_value() ||
            cellFronts->size() != expectedFrontPoint->size() * 2u ||
            alive->size() != expectedFrontPoint->size())
        {
            passed = false;
        }
        else
        {
            int64_t frontPointDiff = 0;

            for (size_t flat = 0u; flat < expectedFrontPoint->size(); ++flat)
            {
                if ((*alive)[flat] != 0u && (*cellFronts)[flat * 2u] != (*expectedFrontPoint)[flat])
                {
                    ++frontPointDiff;
                }
            }

            std::println("chain p4_cell_front_point: {} differ (allowed fewer than {})", frontPointDiff, k_AllowedFrontPointTies);
            passed = (frontPointDiff < k_AllowedFrontPointTies) && passed;
        }

        return CompareTorqueSums("chain p6", buffers, context.Reference) && passed;
    }

    namespace
    {
        [[nodiscard]] std::optional<std::vector<std::byte>> ReadBinaryFile(const std::filesystem::path& path)
        {
            std::ifstream file{ path, std::ios::binary | std::ios::ate };
            if (!file)
            {
                return std::nullopt;
            }

            const std::streamsize size = file.tellg();
            if (size < 0)
            {
                return std::nullopt;
            }

            file.seekg(0, std::ios::beg);
            std::vector<std::byte> bytes(static_cast<size_t>(size));
            if (size > 0 && !file.read(reinterpret_cast<char*>(bytes.data()), size))
            {
                return std::nullopt;
            }

            return bytes;
        }

        struct FrontSnapshotMeta
        {
            uint32_t Order{ 0u };
            uint32_t PointCount{ 0u };
            uint32_t PlateCount{ 0u };
            uint32_t LiveCount{ 0u };
            float Dt{ 0.0f };
            float Time{ 0.0f };
            bool UseByteCrustFlags{ true };
        };

        [[nodiscard]] std::optional<FrontSnapshotMeta> ReadFrontSnapshotMeta(const std::filesystem::path& path)
        {
            std::ifstream file{ path };
            if (!file)
            {
                return std::nullopt;
            }

            FrontSnapshotMeta meta;
            std::string line;
            while (std::getline(file, line))
            {
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                {
                    continue;
                }

                const std::string key = line.substr(0u, eq);
                const std::string val = line.substr(eq + 1u);

                if (key == "order") { meta.Order = static_cast<uint32_t>(std::stoul(val)); }
                else if (key == "point_count") { meta.PointCount = static_cast<uint32_t>(std::stoul(val)); }
                else if (key == "plate_count") { meta.PlateCount = static_cast<uint32_t>(std::stoul(val)); }
                else if (key == "live_count") { meta.LiveCount = static_cast<uint32_t>(std::stoul(val)); }
                else if (key == "dt") { meta.Dt = std::stof(val); }
                else if (key == "time") { meta.Time = std::stof(val); }
                else if (key == "use_byte_crust_flags") { meta.UseByteCrustFlags = (std::stoi(val) != 0); }
            }

            if (meta.Order == 0u || meta.PointCount == 0u || meta.PlateCount == 0u || meta.LiveCount == 0u)
            {
                return std::nullopt;
            }

            return meta;
        }

        [[nodiscard]] std::vector<std::byte> PackSnapshotCrustFlags(std::span<const std::byte> raw_flags,
                                                                    bool source_is_bytes,
                                                                    CrustFlagStorage target_storage)
        {
            if (source_is_bytes && target_storage == CrustFlagStorage::Bytes)
            {
                return std::vector<std::byte>(raw_flags.begin(), raw_flags.end());
            }

            if (!source_is_bytes && target_storage == CrustFlagStorage::Words)
            {
                return std::vector<std::byte>(raw_flags.begin(), raw_flags.end());
            }

            if (source_is_bytes && target_storage == CrustFlagStorage::Words)
            {
                std::vector<uint32_t> words(raw_flags.size());
                for (size_t i = 0u; i < raw_flags.size(); ++i)
                {
                    words[i] = static_cast<uint32_t>(std::to_integer<uint8_t>(raw_flags[i]));
                }
                const auto span = std::as_bytes(std::span{ words });
                return std::vector<std::byte>(span.begin(), span.end());
            }

            const size_t count = raw_flags.size() / sizeof(uint32_t);
            std::vector<std::byte> bytes(count);
            for (size_t i = 0u; i < count; ++i)
            {
                uint32_t word = 0u;
                std::memcpy(&word, raw_flags.data() + i * sizeof(uint32_t), sizeof(uint32_t));
                bytes[i] = static_cast<std::byte>(word & 0xFFu);
            }
            return bytes;
        }
    }

    // Largest relief difference (km) one cell may show between the brute-force and the JFA front uplift.
    constexpr double k_FrontJfaMaxUpliftDiffKm = 0.170;

    bool RunFrontJfaCheck(CheckContext& context)
    {
        if (context.FrontSnapshotDir.empty())
        {
            std::println("front-jfa: SKIP (pass --front-snapshot=<dir> from PlanetGenLoom --dump-front-snapshot)");
            return true;
        }

        const std::optional<FrontSnapshotMeta> meta = ReadFrontSnapshotMeta(context.FrontSnapshotDir / "meta.txt");
        const std::optional<std::vector<std::byte>> rotations = ReadBinaryFile(context.FrontSnapshotDir / "rotations.bin");
        const std::optional<std::vector<std::byte>> owners = ReadBinaryFile(context.FrontSnapshotDir / "owners.bin");
        const std::optional<std::vector<std::byte>> frontData = ReadBinaryFile(context.FrontSnapshotDir / "front_data.bin");
        const std::optional<std::vector<std::byte>> rawFlags = ReadBinaryFile(context.FrontSnapshotDir / "crust_flags.bin");
        const std::optional<std::vector<std::byte>> crustState = ReadBinaryFile(context.FrontSnapshotDir / "crust_state.bin");
        const std::optional<std::vector<std::byte>> liveOffsets = ReadBinaryFile(context.FrontSnapshotDir / "plate_live_offset.bin");
        const std::optional<std::vector<std::byte>> liveCells = ReadBinaryFile(context.FrontSnapshotDir / "live_cell.bin");
        const std::optional<std::vector<std::byte>> shapingBytes = ReadBinaryFile(context.FrontSnapshotDir / "shaping_params.bin");

        if (!meta.has_value() || !rotations.has_value() || !owners.has_value() || !frontData.has_value() ||
            !rawFlags.has_value() || !crustState.has_value() || !liveOffsets.has_value() ||
            !liveCells.has_value() || !shapingBytes.has_value())
        {
            std::println(stderr, "front-jfa: failed to load snapshot files from {}", context.FrontSnapshotDir.string());
            return false;
        }

        constexpr std::array<std::string_view, 13> k_EntryPoints
        {
            "CountFrontPointsCS", "OffsetFrontPointsCS", "ScatterFrontPointsCS",
            "SortFrontPointsCS", "BuildFrontTileCapsCS", "FrontDistanceAndUpliftCS",
            "BuildPositionOctCS", "JfaSeedFrontsCS", "JfaStepCS", "JfaCoarseSeedCS", "JfaCoarseStepCS",
            "JfaTailCS", "FrontUpliftFromJfaCS",
        };
        const PlanetGpuResult<std::unique_ptr<PlanetShaders>> shaders =
            context.Session.CreateShaders(context.CrustFlags, k_EntryPoints);
        if (!shaders.has_value())
        {
            return false;
        }

        const CrustFlagStorage storage = (*shaders)->CrustFlags();
        const std::string_view flagBufferName = CrustFlagBufferNames(storage);
        const std::vector<std::byte> packedFlags = PackSnapshotCrustFlags(*rawFlags, meta->UseByteCrustFlags, storage);

        const uint32_t pointCount = meta->PointCount;
        const uint32_t plateCount = meta->PlateCount;
        const uint32_t liveCount = meta->LiveCount;

        // FrontTypes is FrontData .w (the type word of each float4), as StoreFrontState writes it.
        const size_t frontCount = frontData->size() / (4u * sizeof(float));
        std::vector<uint32_t> frontTypes(frontCount);

        for (size_t point = 0u; point < frontCount; ++point)
        {
            std::memcpy(&frontTypes[point], frontData->data() + point * 4u * sizeof(float) + 3u * sizeof(float), sizeof(uint32_t));
        }

        const std::span<const std::byte> frontTypeBytes = std::as_bytes(std::span{ frontTypes });

        // Owners: snapshots from before 2026-12-02 hold int4 per point; the GPU now takes two packed words.
        std::vector<std::byte> ownersBytes = *owners;

        if (owners->size() == static_cast<size_t>(pointCount) * sizeof(math::Int4))
        {
            std::vector<math::Int4> unpacked(pointCount);
            std::memcpy(unpacked.data(), owners->data(), owners->size());
            const std::vector<uint32_t> packed = PackOwners(unpacked);
            const std::span<const std::byte> packedBytes = std::as_bytes(std::span{ packed });
            ownersBytes.assign(packedBytes.begin(), packedBytes.end());
        }
        const size_t cellCount = static_cast<size_t>(pointCount) * static_cast<size_t>(plateCount);

        const std::array<UniformValue, 5> stepValues
        {
            UniformUint("PointCount", pointCount),
            UniformUint("PlateCount", plateCount),
            UniformFloat("TimeStepMy", meta->Dt),
            UniformUint("HealpixOrder", meta->Order),
            UniformUint("PoolTiles", (pointCount / 64u) * plateCount),
        };
        const std::array<UniformValue, 1> upliftTime{ UniformFloat("Time", meta->Time) };

        // ---- Path A: Frozen Brute-Force (FrontIndex.slang + FrontDistanceAndUpliftCS) ----
        std::vector<int32_t> bfCellFronts;
        std::vector<math::Float4> bfCrustState;
        {
            GpuBuffers bfBuffers(context.Session.Resources());
            const std::array<ZeroBufferSpec, 7> bfZeroed
            {
                ZeroBufferSpec{ "PlateFrontPointCount", static_cast<size_t>(plateCount) * sizeof(uint32_t), false },
                ZeroBufferSpec{ "PlateFrontPointCursor", static_cast<size_t>(plateCount) * sizeof(uint32_t), false },
                ZeroBufferSpec{ "PlateFrontPointOffset", (static_cast<size_t>(plateCount) + 1u) * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontTileDispatch", 3u * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontPoints", static_cast<size_t>(pointCount) * 4u * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontTileCaps", static_cast<size_t>(DivRoundUp(pointCount, 64u)) * 4u * sizeof(float), false },
                ZeroBufferSpec{ "CellFronts", cellCount * 2u * sizeof(int32_t), true },
            };

            if (bfBuffers.AddUniformFrom(**shaders, "CountFrontPointsCS", "StepParams", stepValues) != PlanetGpuError::Success ||
                bfBuffers.AddUniformFrom(**shaders, "FrontDistanceAndUpliftCS", "UpliftConstants", upliftTime) != PlanetGpuError::Success ||
                bfBuffers.AddUniform("ShapingConstants", *shapingBytes) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("Rotations", *rotations, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("Owners", ownersBytes, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("FrontData", *frontData, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("FrontTypes", frontTypeBytes, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage(flagBufferName, packedFlags, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("CrustState", *crustState, true) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("PlateLiveOffset", *liveOffsets, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("LiveCell", *liveCells, false) != PlanetGpuError::Success ||
                bfBuffers.AddZeroedStorage("FrontJfaIn", sizeof(uint32_t), false) != PlanetGpuError::Success ||
                bfBuffers.AddZeroedStorage("FrontJfaOut", sizeof(uint32_t), false) != PlanetGpuError::Success ||
                bfBuffers.AddZeroedStorage("PositionOct", sizeof(uint32_t), false) != PlanetGpuError::Success ||
                bfBuffers.AddZeroedStorage("JfaTileFlags", sizeof(uint32_t), false) != PlanetGpuError::Success ||
                bfBuffers.AddZeroedStorage("CoarseJfaIn", 2u * sizeof(uint32_t), false) != PlanetGpuError::Success ||
                bfBuffers.AddZeroedStorage("CoarseJfaOut", 2u * sizeof(uint32_t), false) != PlanetGpuError::Success ||
                !AddIdentityTileBuffers(bfBuffers, StepSize{ pointCount, plateCount }) ||
                !AddZeroedBuffers(bfBuffers, bfZeroed))
            {
                return false;
            }

            BoundResources bfResources = bfBuffers.Bound();
            bfResources["PositionOctIn"] = bfResources.at("PositionOct");
            const PlanetGpuResult<std::unique_ptr<PassBindings>> bfBindings = (*shaders)->Bind(bfResources);
            const std::optional<rhi::BufferHandle> frontTileDispatch = bfBuffers.Handle("FrontTileDispatch");
            if (!bfBindings.has_value() || !frontTileDispatch.has_value())
            {
                return false;
            }

            rhi::CommandBuffer cmd = context.Session.BeginCommands();
            (*shaders)->RecordDispatch(cmd, **bfBindings, "CountFrontPointsCS", pointCount);
            RecordComputeBarrier(cmd);
            (*shaders)->RecordDispatch(cmd, **bfBindings, "OffsetFrontPointsCS", 1u);
            RecordIndirectBarrier(cmd);
            (*shaders)->RecordDispatch(cmd, **bfBindings, "ScatterFrontPointsCS", pointCount);
            RecordComputeBarrier(cmd);
            (*shaders)->RecordDispatch(cmd, **bfBindings, "SortFrontPointsCS", plateCount * k_SortGroupSize);
            RecordComputeBarrier(cmd);
            (*shaders)->RecordDispatchIndirect(cmd, **bfBindings, "BuildFrontTileCapsCS", *frontTileDispatch, 0u);
            RecordComputeBarrier(cmd);
            (*shaders)->RecordDispatch(cmd, **bfBindings, "FrontDistanceAndUpliftCS", liveCount);
            bfBuffers.RecordReadbackCopies(cmd);

            if (!context.Session.SubmitAndWait(cmd))
            {
                return false;
            }

            const PlanetGpuResult<std::vector<int32_t>> readFronts = bfBuffers.ReadInts("CellFronts");
            const PlanetGpuResult<std::vector<math::Float4>> readState = bfBuffers.ReadFloat4s("CrustState");
            if (!readFronts.has_value() || !readState.has_value())
            {
                return false;
            }

            bfCellFronts = *readFronts;
            bfCrustState = *readState;
        }

        // ---- Path B: HEALPix World-Grid JFA+1 (JfaSeedFrontsCS + JfaStepCS + FrontUpliftFromJfaCS) ----
        std::vector<int32_t> jfaCellFronts;
        std::vector<math::Float4> jfaCrustState;
        {
            GpuBuffers jfaBuffers(context.Session.Resources());
            const size_t jfaBytes = static_cast<size_t>(pointCount) * sizeof(uint32_t);
            const size_t coarseBytes = (static_cast<size_t>(pointCount) / 16u) * 2u * sizeof(uint32_t);
            const std::array<ZeroBufferSpec, 13> jfaZeroed
            {
                ZeroBufferSpec{ "PositionOct", jfaBytes, false },
                ZeroBufferSpec{ "JfaTileFlags", (static_cast<size_t>(pointCount) / 256u) * sizeof(uint32_t), false },
                ZeroBufferSpec{ "CoarseJfaA", coarseBytes, false },
                ZeroBufferSpec{ "CoarseJfaB", coarseBytes, false },
                ZeroBufferSpec{ "PlateFrontPointCount", sizeof(uint32_t), false },
                ZeroBufferSpec{ "PlateFrontPointCursor", sizeof(uint32_t), false },
                ZeroBufferSpec{ "PlateFrontPointOffset", sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontTileDispatch", 3u * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontPoints", 4u * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontTileCaps", 4u * sizeof(float), false },
                ZeroBufferSpec{ "FrontJfaA", jfaBytes, false },
                ZeroBufferSpec{ "FrontJfaB", jfaBytes, false },
                ZeroBufferSpec{ "CellFronts", cellCount * 2u * sizeof(int32_t), true },
            };

            if (jfaBuffers.AddUniformFrom(**shaders, "JfaSeedFrontsCS", "StepParams", stepValues) != PlanetGpuError::Success ||
                jfaBuffers.AddUniformFrom(**shaders, "FrontUpliftFromJfaCS", "UpliftConstants", upliftTime) != PlanetGpuError::Success ||
                jfaBuffers.AddUniform("ShapingConstants", *shapingBytes) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("Rotations", *rotations, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("Owners", ownersBytes, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("FrontData", *frontData, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("FrontTypes", frontTypeBytes, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage(flagBufferName, packedFlags, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("CrustState", *crustState, true) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("PlateLiveOffset", *liveOffsets, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("LiveCell", *liveCells, false) != PlanetGpuError::Success ||
                !AddIdentityTileBuffers(jfaBuffers, StepSize{ pointCount, plateCount }) ||
                !AddZeroedBuffers(jfaBuffers, jfaZeroed))
            {
                return false;
            }

            // Fine JFA reads A and writes B in both maps; the coarse buffers swap between them.
            BoundResources resAB = jfaBuffers.Bound();
            resAB["FrontJfaIn"] = resAB.at("FrontJfaA");
            resAB["FrontJfaOut"] = resAB.at("FrontJfaB");
            resAB["CoarseJfaIn"] = resAB.at("CoarseJfaA");
            resAB["CoarseJfaOut"] = resAB.at("CoarseJfaB");
            resAB["PositionOctIn"] = resAB.at("PositionOct");
            BoundResources resBA = jfaBuffers.Bound();
            resBA["FrontJfaIn"] = resBA.at("FrontJfaB");
            resBA["FrontJfaOut"] = resBA.at("FrontJfaA");
            resBA["CoarseJfaIn"] = resBA.at("CoarseJfaB");
            resBA["CoarseJfaOut"] = resBA.at("CoarseJfaA");
            resBA["PositionOctIn"] = resBA.at("PositionOct");
            BoundResources resCoarseBA = jfaBuffers.Bound();
            resCoarseBA["FrontJfaIn"] = resCoarseBA.at("FrontJfaA");
            resCoarseBA["FrontJfaOut"] = resCoarseBA.at("FrontJfaB");
            resCoarseBA["CoarseJfaIn"] = resCoarseBA.at("CoarseJfaB");
            resCoarseBA["CoarseJfaOut"] = resCoarseBA.at("CoarseJfaA");
            resCoarseBA["PositionOctIn"] = resCoarseBA.at("PositionOct");

            const PlanetGpuResult<std::unique_ptr<PassBindings>> bindAB = (*shaders)->Bind(resAB);
            const PlanetGpuResult<std::unique_ptr<PassBindings>> bindBA = (*shaders)->Bind(resBA);
            const PlanetGpuResult<std::unique_ptr<PassBindings>> bindCoarseBA = (*shaders)->Bind(resCoarseBA);
            if (!bindAB.has_value() || !bindBA.has_value() || !bindCoarseBA.has_value())
            {
                return false;
            }

            // Same schedule as RegisterPlanetGraph. From order 5: coarse JFA+1 at order - 2, then JfaTailCS (upsample
            // + steps 4, 2, 1, 1; its 8-pixel halo needs sideLength > 23). Below that: flat JFA+1.
            const bool coarseToFine = meta->Order >= 5u;
            const uint32_t gridOrder = coarseToFine ? (meta->Order - 2u) : meta->Order;
            const uint32_t jfaStepCount = gridOrder + 1u;
            const uint32_t coarseCells = pointCount / 16u;
            uint32_t jumpStep = 1u << (gridOrder - 1u);

            rhi::CommandBuffer cmd = context.Session.BeginCommands();
            (*shaders)->RecordDispatch(cmd, **bindAB, "BuildPositionOctCS", pointCount);
            RecordComputeBarrier(cmd);
            // Seed writes FrontJfaOut = FrontJfaA via bindBA
            (*shaders)->RecordDispatch(cmd, **bindBA, "JfaSeedFrontsCS", pointCount);
            const PassBindings* upliftBind = nullptr;

            if (coarseToFine)
            {
                // Coarse seed: FrontJfaIn = A, CoarseJfaOut = CoarseA
                RecordComputeBarrier(cmd);
                (*shaders)->RecordDispatch(cmd, **bindCoarseBA, "JfaCoarseSeedCS", coarseCells);

                for (uint32_t stepIndex = 0u; stepIndex < jfaStepCount; ++stepIndex)
                {
                    RecordComputeBarrier(cmd);
                    const PassBindings& stepBind = (stepIndex % 2u == 0u) ? **bindAB : **bindCoarseBA;
                    (*shaders)->RecordDispatchWithPushConstants(
                        cmd, stepBind, "JfaCoarseStepCS", coarseCells, std::as_bytes(std::span{ &jumpStep, 1u }));
                    jumpStep = (jumpStep > 1u) ? (jumpStep >> 1u) : 1u;
                }

                // Tail: FrontJfaIn = A, FrontJfaOut = B, CoarseJfaIn = the last coarse output
                RecordComputeBarrier(cmd);
                const PassBindings& tailBind = (jfaStepCount % 2u == 0u) ? **bindAB : **bindCoarseBA;
                (*shaders)->RecordDispatch(cmd, tailBind, "JfaTailCS", pointCount);
                upliftBind = &(**bindBA);
            }
            else
            {
                for (uint32_t stepIndex = 0u; stepIndex < jfaStepCount; ++stepIndex)
                {
                    RecordComputeBarrier(cmd);
                    const PassBindings& stepBind = (stepIndex % 2u == 0u) ? **bindAB : **bindBA;
                    (*shaders)->RecordDispatchWithPushConstants(
                        cmd, stepBind, "JfaStepCS", pointCount, std::as_bytes(std::span{ &jumpStep, 1u }));
                    jumpStep = (jumpStep > 1u) ? (jumpStep >> 1u) : 1u;
                }

                // Final JFA output sits in A when the step count is even (bindAB reads A), B when odd (bindBA reads B)
                upliftBind = (jfaStepCount % 2u == 0u) ? &(**bindAB) : &(**bindBA);
            }

            RecordComputeBarrier(cmd);
            (*shaders)->RecordDispatch(cmd, *upliftBind, "FrontUpliftFromJfaCS", liveCount);
            jfaBuffers.RecordReadbackCopies(cmd);

            if (!context.Session.SubmitAndWait(cmd))
            {
                return false;
            }

            const PlanetGpuResult<std::vector<int32_t>> readFronts = jfaBuffers.ReadInts("CellFronts");
            const PlanetGpuResult<std::vector<math::Float4>> readState = jfaBuffers.ReadFloat4s("CrustState");
            if (!readFronts.has_value() || !readState.has_value())
            {
                return false;
            }

            jfaCellFronts = *readFronts;
            jfaCrustState = *readState;
        }

        // ---- Compare Path A vs Path B across all live cells ----
        const double spacingKm = PointSpacingRadians(static_cast<int32_t>(pointCount)) * k_PlanetRadiusKm;
        std::vector<uint32_t> liveCellIds(liveCount);
        std::memcpy(liveCellIds.data(), liveCells->data(), liveCells->size());
        std::vector<math::Float4> initialState(cellCount);
        std::memcpy(initialState.data(), crustState->data(), crustState->size());

        int64_t activeCount = 0;
        int64_t changedCount = 0;
        int64_t bisectorTies = 0;
        int64_t plateLimitOrBuried = 0;
        int64_t nonFiniteCount = 0;
        double maxDistErrKm = 0.0;
        double maxUpliftDiffKm = 0.0;
        uint32_t worstUpliftCell = 0u;
        std::vector<double> activeDistErrors;
        activeDistErrors.reserve(liveCount / 4u);

        for (uint32_t i = 0u; i < liveCount; ++i)
        {
            const uint32_t flat = liveCellIds[i];
            const uint8_t flagByte = meta->UseByteCrustFlags
                ? std::to_integer<uint8_t>((*rawFlags)[flat])
                : static_cast<uint8_t>(std::to_integer<uint8_t>((*rawFlags)[flat * 4u]));
            const bool isCont = (flagByte & 2u) != 0u;
            const float maxCheckReachKm = isCont ? 2250.0f : 450.0f;

            const int32_t bfFront = bfCellFronts[static_cast<size_t>(flat) * 2u];
            const float bfDist = std::bit_cast<float>(bfCellFronts[static_cast<size_t>(flat) * 2u + 1u]);
            const int32_t jfaFront = jfaCellFronts[static_cast<size_t>(flat) * 2u];
            const float jfaDist = std::bit_cast<float>(jfaCellFronts[static_cast<size_t>(flat) * 2u + 1u]);

            const float bfRelief = bfCrustState[flat].x;
            const float jfaRelief = jfaCrustState[flat].x;
            if (!std::isfinite(bfRelief) || !std::isfinite(jfaRelief))
            {
                ++nonFiniteCount;
                continue;
            }

            const double upliftDiff = std::fabs(static_cast<double>(jfaRelief) - static_cast<double>(bfRelief));

            if (upliftDiff > maxUpliftDiffKm)
            {
                maxUpliftDiffKm = upliftDiff;
                worstUpliftCell = flat;
            }

            const bool bfInReach = (bfFront >= 0) && (bfDist <= maxCheckReachKm);
            const bool jfaInReach = (jfaFront >= 0) && (jfaDist <= maxCheckReachKm);
            if (!bfInReach && !jfaInReach && upliftDiff == 0.0)
            {
                continue;
            }

            ++activeCount;

            if (bfFront != jfaFront)
            {
                ++changedCount;
                if (bfFront >= 0 && jfaFront >= 0 && std::isfinite(bfDist) && std::isfinite(jfaDist))
                {
                    const double errKm = std::fabs(static_cast<double>(jfaDist) - static_cast<double>(bfDist));
                    if (errKm <= 0.5 * spacingKm)
                    {
                        ++bisectorTies;
                    }
                    else
                    {
                        ++plateLimitOrBuried;
                    }
                }
                else
                {
                    ++plateLimitOrBuried;
                }
            }

            if (bfFront >= 0 && jfaFront >= 0 && std::isfinite(bfDist) && std::isfinite(jfaDist))
            {
                const double errKm = std::fabs(static_cast<double>(jfaDist) - static_cast<double>(bfDist));
                maxDistErrKm = std::max(maxDistErrKm, errKm);
                activeDistErrors.push_back(errKm);
            }
        }

        double p999DistErrKm = 0.0;
        if (!activeDistErrors.empty())
        {
            const size_t idx999 = std::min(
                activeDistErrors.size() - 1u,
                static_cast<size_t>(static_cast<double>(activeDistErrors.size()) * 0.999));
            std::nth_element(activeDistErrors.begin(), activeDistErrors.begin() + static_cast<std::ptrdiff_t>(idx999), activeDistErrors.end());
            p999DistErrKm = activeDistErrors[idx999];
        }

        std::println("front-jfa (order {}, dx={:.2f} km): active={}, changed={} (bisector_ties={}, plate_limit_or_buried={})",
                     meta->Order, spacingKm, activeCount, changedCount, bisectorTies, plateLimitOrBuried);
        std::println("front-jfa error: dist p99.9={:.3f} km, max={:.3f} km | max uplift diff={:.6f} km | nonFinite={}",
                     p999DistErrKm, maxDistErrKm, maxUpliftDiffKm, nonFiniteCount);

        // The cell with the largest uplift difference: cell = plate * pointCount + plate-frame pixel.
        const size_t worst = static_cast<size_t>(worstUpliftCell);
        std::println("front-jfa worst uplift cell {} (plate {}, pixel {}): bf front {} at {:.2f} km, jfa front {} at {:.2f} km, "
                     "relief bf {:.4f} jfa {:.4f} start {:.4f}",
                     worstUpliftCell, worstUpliftCell / pointCount, worstUpliftCell % pointCount,
                     bfCellFronts[worst * 2u], std::bit_cast<float>(bfCellFronts[worst * 2u + 1u]),
                     jfaCellFronts[worst * 2u], std::bit_cast<float>(jfaCellFronts[worst * 2u + 1u]),
                     bfCrustState[worst].x, jfaCrustState[worst].x, initialState[worst].x);

        // Gate on uplift, not distance (board P1, 12-02): the coarse-to-fine JFA moves a far pixel's front by up to
        // ~2 cells, which the smooth uplift profile hides; 0.170 km is the flat JFA's worst cell at order 9.
        return nonFiniteCount == 0 && maxUpliftDiffKm <= k_FrontJfaMaxUpliftDiffKm;
    }

    namespace
    {
        int64_t VerifyPlateCaps(std::span<const math::Float4> centres,
                                std::span<const float> spreads,
                                const HostLiveList& expected,
                                int32_t point_count,
                                int32_t plate_count,
                                double& largest_spread)
        {
            // The float dot product on the GPU may round the other way, so the spread may be short by 1e-6
            constexpr double k_SpreadRounding = 1.0e-6;
            int64_t capsWrong = 0;

            for (int32_t plate = 0; plate < plate_count; ++plate)
            {
                const size_t plateIndex = static_cast<size_t>(plate);
                const math::Float4& centre = centres[plateIndex];
                const uint32_t begin = expected.Offsets[plateIndex];
                const uint32_t end = expected.Offsets[plateIndex + 1u];

                if (begin == end)
                {
                    capsWrong += centre.w == k_CapEmpty ? 0 : 1;
                    continue;
                }

                if (centre.w != k_CapValid)
                {
                    ++capsWrong;
                    continue;
                }

                double needed = 0.0;
                const math::Float3 unit = centre.xyz();

                for (uint32_t entry = begin; entry < end; ++entry)
                {
                    const int32_t cell = static_cast<int32_t>(expected.Cells[entry] % static_cast<uint32_t>(point_count));
                    const Double3 point = LatticePointDouble(cell, point_count);
                    const double cosine = Dot(point, unit);
                    needed = std::max(needed, 1.0 - cosine);
                }

                largest_spread = std::max(largest_spread, needed);
                capsWrong += needed <= static_cast<double>(spreads[plateIndex]) + k_SpreadRounding ? 0 : 1;
            }

            return capsWrong;
        }
    }
}
