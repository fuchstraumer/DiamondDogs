#include "StepChecks.hpp"
#include "CheckHarness.hpp"
#include "CommandBuffer.hpp"
#include "GpuBuffers.hpp"
#include "OwnersPacking.hpp"
#include "PlanetBufferSizes.hpp"
#include "PlanetGpuErrors.hpp"
#include "PlanetSession.hpp"
#include "PlanetShaders.hpp"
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
        constexpr std::array<std::string_view, 33> k_AllEntryPoints
        {
            "HealpixProbeCS",
            "DetectCollisionsCS", "SelectCollisionPairCS", "BkeTileInitAndLocalUnionCS", "BkeStitchSeamsCS", "BkeFlattenCS",
            "MarkTerraneSeedsCS", "CountTerraneCS", "DecideTransferCS", "TransferTerraneDirectCS", "ClearSourceTerraneCS",
            "ComputeSutureCapSpreadCS", "NearestSuturePointCS", "EscapeHistogramCS", "EscapePrefixSumCS", "ApplyEscapeAndSurgeCS",
            "RefreshOwnersAfterCollisionCS",
            "ApplyMantlePlumesCS", "MovePlatesCS", "ClearStepCountersCS",
            "CountFrontPointsCS", "OffsetFrontPointsCS", "ScatterFrontPointsCS", "SortFrontPointsCS",
            "BuildFrontTileCapsCS", "FrontDistanceAndUpliftCS",
            "BuildPositionOctCS", "JfaSeedFrontsCS", "JfaStepCS", "JfaCoarseSeedCS", "JfaCoarseStepCS",
            "JfaTailCS", "FrontUpliftFromJfaCS",
        };

        constexpr std::array<NamedCheck, 4> k_AllChecks
        {
            NamedCheck{ "healpix", RunHealpixCheck },
            NamedCheck{ "collide", RunCollideCheck },
            NamedCheck{ "plumes", RunPlumesCheck },
            NamedCheck{ "front-jfa", RunFrontJfaCheck },
        };

        constexpr std::array<NamedCheck, 3> k_DefaultChecks
        {
            NamedCheck{ "healpix", RunHealpixCheck },
            NamedCheck{ "collide", RunCollideCheck },
            NamedCheck{ "plumes", RunPlumesCheck },
        };
    }

    std::span<const std::string_view> AllCheckEntryPoints() noexcept
    {
        return k_AllEntryPoints;
    }

    std::span<const NamedCheck> AllChecks() noexcept
    {
        return k_AllChecks;
    }

    std::span<const NamedCheck> DefaultChecks() noexcept
    {
        return k_DefaultChecks;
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

        std::vector<math::Float4> rotFloat4s(rotations->size() / sizeof(math::Float4));
        std::memcpy(rotFloat4s.data(), rotations->data(), rotFloat4s.size() * sizeof(math::Float4));
        const std::vector<math::Float4> packedPlateMotion = PackPlateMotion(rotFloat4s, {}, {}, plateCount);

        std::vector<uint32_t> packedLiveCell(k_LiveOffsetHeaderWords + liveCells->size() / sizeof(uint32_t), 0u);
        std::memcpy(packedLiveCell.data(), liveOffsets->data(),
                    std::min(liveOffsets->size(), static_cast<size_t>(k_LiveOffsetHeaderWords) * sizeof(uint32_t)));
        std::memcpy(packedLiveCell.data() + k_LiveOffsetHeaderWords, liveCells->data(), liveCells->size());

        // ---- Path A: Frozen Brute-Force (FrontIndex.slang + FrontDistanceAndUpliftCS) ----
        std::vector<int32_t> bfCellFronts;
        std::vector<math::Float4> bfCrustState;
        {
            GpuBuffers bfBuffers(context.Session.Resources());
            const std::array<ZeroBufferSpec, 6> bfZeroed
            {
                ZeroBufferSpec{ "PlateStats", StepBufferWordCount(BufferExtent::PlateStats, { pointCount, plateCount }) * sizeof(uint32_t), false },
                ZeroBufferSpec{ "PlateFrontPointOffset", (static_cast<size_t>(plateCount) + 1u) * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontTileDispatch", 3u * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontPoints", static_cast<size_t>(pointCount) * 4u * sizeof(uint32_t), false },
                ZeroBufferSpec{ "FrontTileCaps", static_cast<size_t>((pointCount + 63u) / 64u) * 4u * sizeof(float), false },
                ZeroBufferSpec{ "CellFronts", cellCount * 2u * sizeof(int32_t), true },
            };

            if (bfBuffers.AddUniformFrom(**shaders, "CountFrontPointsCS", "StepParams", stepValues) != PlanetGpuError::Success ||
                bfBuffers.AddUniformFrom(**shaders, "FrontDistanceAndUpliftCS", "UpliftConstants", upliftTime) != PlanetGpuError::Success ||
                bfBuffers.AddUniform("ShapingConstants", *shapingBytes) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("PlateMotion", std::as_bytes(std::span{ packedPlateMotion }), false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("Owners", ownersBytes, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("FrontData", *frontData, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("FrontTypes", frontTypeBytes, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage(flagBufferName, packedFlags, false) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("CrustState", *crustState, true) != PlanetGpuError::Success ||
                bfBuffers.AddStorage("LiveCell", std::as_bytes(std::span{ packedLiveCell }), false) != PlanetGpuError::Success ||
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
            const std::array<ZeroBufferSpec, 12> jfaZeroed
            {
                ZeroBufferSpec{ "PositionOct", jfaBytes, false },
                ZeroBufferSpec{ "JfaTileFlags", (static_cast<size_t>(pointCount) / 256u) * sizeof(uint32_t), false },
                ZeroBufferSpec{ "CoarseJfaA", coarseBytes, false },
                ZeroBufferSpec{ "CoarseJfaB", coarseBytes, false },
                ZeroBufferSpec{ "PlateStats", StepBufferWordCount(BufferExtent::PlateStats, { pointCount, plateCount }) * sizeof(uint32_t), false },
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
                jfaBuffers.AddStorage("PlateMotion", std::as_bytes(std::span{ packedPlateMotion }), false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("Owners", ownersBytes, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("FrontData", *frontData, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("FrontTypes", frontTypeBytes, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage(flagBufferName, packedFlags, false) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("CrustState", *crustState, true) != PlanetGpuError::Success ||
                jfaBuffers.AddStorage("LiveCell", std::as_bytes(std::span{ packedLiveCell }), false) != PlanetGpuError::Success ||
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
        constexpr double k_EarthRadiusKm = 6370.0;
        constexpr double k_FourPi = 12.566370614359172;
        const double spacingKm = std::sqrt(k_FourPi / static_cast<double>(pointCount)) * k_EarthRadiusKm;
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

            const float bfThickness = bfCrustState[flat].x;
            const float jfaThickness = jfaCrustState[flat].x;
            if (!std::isfinite(bfThickness) || !std::isfinite(jfaThickness))
            {
                ++nonFiniteCount;
                continue;
            }

            const double airyScale = isCont ? (500.0 / 3300.0) : (350.0 / 2270.0);
            const double upliftDiff = std::fabs(static_cast<double>(jfaThickness) - static_cast<double>(bfThickness)) * airyScale;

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
}
