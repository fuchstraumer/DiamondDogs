#include "CaptureImport.hpp"
#include "geo/Healpix.hpp"
#include "math/MathBits.hpp"
#include "math/MathDouble.hpp"
#include "math/MathWide.hpp"
#include "nlohmann/json_fwd.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <ios>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace planet_view
{
    namespace
    {
        constexpr double k_MetresPerKm = 1000.0;

        // ElevationKm and BlendedElevationKm (CaptureImport.hpp), one cell per lane
        [[nodiscard]] math::DoubleVector ElevationKm4(const ElevationLaw& law,
                                                      math::DoubleVector thickness_km) noexcept;
        [[nodiscard]] math::DoubleVector BlendedElevationKm4(const ElevationLaw& law,
                                                             math::DoubleVector thickness_km,
                                                             math::DoubleVector ocean_elevation_km,
                                                             double blend_km) noexcept;

        // One border texel of a face layer, copied from across the face edge
        [[nodiscard]] float ApronTexel(std::span<const float> values,
                                       uint32_t order,
                                       uint32_t face,
                                       int32_t px,
                                       int32_t py) noexcept;

        [[nodiscard]] std::string FrameTimeList(const CaptureIndex& index)
        {
            std::string list;

            for (const RawFrameInfo& frame : index.Frames)
            {
                list += std::format("{}{:.4f}", list.empty() ? "" : ", ", frame.TimeMy);
            }

            return list;
        }

        // One frame of a raw per-cell float file (index.Frames frames of index.CellCount cells)
        [[nodiscard]] std::expected<std::vector<float>, std::string> ReadFrame(const CaptureIndex& index,
                                                                              const std::filesystem::path& path,
                                                                              uint32_t frame)
        {
            std::ifstream file(path, std::ios::binary);

            if (!file)
            {
                return std::unexpected(std::format("cannot open {}", path.string()));
            }

            const uint64_t frameBytes = index.CellCount * sizeof(float);
            const uint64_t expectedBytes = frameBytes * index.Frames.size();
            const uint64_t fileBytes = std::filesystem::file_size(path);

            if (fileBytes != expectedBytes)
            {
                return std::unexpected(std::format("{} holds {} bytes; {} frames of {} cells need {}", path.string(),
                                                   fileBytes, index.Frames.size(), index.CellCount, expectedBytes));
            }

            std::vector<float> values(index.CellCount);
            file.seekg(static_cast<std::streamoff>(frameBytes * frame));
            file.read(reinterpret_cast<char*>(values.data()), static_cast<std::streamsize>(frameBytes));

            if (!file)
            {
                return std::unexpected(std::format("cannot read frame {} of {}", frame, path.string()));
            }

            return values;
        }

        math::DoubleVector ElevationKm4(const ElevationLaw& law, math::DoubleVector thickness_km) noexcept
        {
            using math::DoubleVector;

            const DoubleVector land = (thickness_km - DoubleVector::Replicate(law.T0Km)) * law.ElevPerT;
            const math::VectorMaskD isLand =
                thickness_km.CompareGreater(DoubleVector::Replicate(law.LandEpsKm));
            return math::Select(isLand, DoubleVector::Replicate(law.OceanFloorKm), land);
        }

        math::DoubleVector BlendedElevationKm4(const ElevationLaw& law,
                                               math::DoubleVector thickness_km,
                                               math::DoubleVector ocean_elevation_km,
                                               double blend_km) noexcept
        {
            using math::DoubleVector;

            // operand order keeps a NaN and a -0.0 as std::clamp does
            const DoubleVector ratio = thickness_km / blend_km;
            const DoubleVector u = DoubleVector::Replicate(1.0).Min(DoubleVector::Zero().Max(ratio));
            const DoubleVector blend = u * u * (DoubleVector::Replicate(3.0) - u * 2.0);
            const DoubleVector airy = (thickness_km - DoubleVector::Replicate(law.T0Km)) * law.ElevPerT;
            const DoubleVector seamount =
                thickness_km.MultiplyAdd(DoubleVector::Replicate(law.ElevPerT), ocean_elevation_km);
            return (airy - seamount).MultiplyAdd(blend, seamount);
        }

        float ApronTexel(std::span<const float> values,
                         uint32_t order,
                         uint32_t face,
                         int32_t px,
                         int32_t py) noexcept
        {
            // W, NW, N, NE, E, SE, S, SW, as HealpixNeighbors8 returns them, indexed by (dx + 1, dy + 1)
            constexpr std::array<std::array<int32_t, 3>, 3> k_Slot
            {
                {
                    { 7, 0, 1 },
                    { 6, -1, 2 },
                    { 5, 4, 3 },
                },
            };

            const int32_t side = 1 << order;
            const int32_t x = std::clamp(px - 1, 0, side - 1);
            const int32_t y = std::clamp(py - 1, 0, side - 1);
            const int32_t dx = (px - 1 < 0) ? -1 : ((px - 1 >= side) ? 1 : 0);
            const int32_t dy = (py - 1 < 0) ? -1 : ((py - 1 >= side) ? 1 : 0);
            const geo::HealpixFacePixel pixel{ .Face = face,
                                               .X = static_cast<uint32_t>(x),
                                               .Y = static_cast<uint32_t>(y) };
            const uint64_t index = geo::HealpixFromFacePixel(pixel, order);
            const std::array<int64_t, 8> neighbours = geo::HealpixNeighbors8(index, order);
            const int64_t across = neighbours[k_Slot[dx + 1][dy + 1]];

            if (across >= 0)
            {
                return values[static_cast<uint64_t>(across)];
            }

            // a face corner where only 3 faces meet: the mean of the two edge neighbours
            const int64_t alongX = neighbours[k_Slot[dx + 1][1]];
            const int64_t alongY = neighbours[k_Slot[1][dy + 1]];
            return 0.5f * (values[static_cast<uint64_t>(alongX)] + values[static_cast<uint64_t>(alongY)]);
        }
    }

    std::expected<CaptureIndex, std::string> ReadCaptureIndex(const std::filesystem::path& captureDir)
    {
        const std::filesystem::path indexPath = captureDir / "raw_frames.json";
        std::ifstream file(indexPath);

        if (!file)
        {
            return std::unexpected(std::format("cannot open {} (run PlanetContinuumSphere with --dump-raw-window)",
                                               indexPath.string()));
        }

        const nlohmann::json json = nlohmann::json::parse(file, nullptr, false);

        if (json.is_discarded() || !json.contains("order") || !json.contains("cells") || !json.contains("frames"))
        {
            return std::unexpected(std::format("{} is not a raw frame index", indexPath.string()));
        }

        CaptureIndex index
        {
            .Dir = captureDir,
            .Order = json["order"].get<uint32_t>(),
            .CellCount = json["cells"].get<uint64_t>(),
            .Law = k_ContinuumV1ElevationLaw,
            .LawFromCapture = false,
            .Ocean = std::nullopt,
            .Flexure = std::nullopt,
            .Basalt = std::nullopt,
            .Frames = {},
        };

        if (index.Order > geo::k_HealpixMaxOrder || index.CellCount != geo::HealpixPixelCount(index.Order))
        {
            return std::unexpected(std::format("{}: {} cells do not match order {}", indexPath.string(),
                                               index.CellCount, index.Order));
        }

        if (json.contains("elevation"))
        {
            const nlohmann::json& law = json["elevation"];
            index.Law = ElevationLaw
            {
                .T0Km = law["t0_km"].get<double>(),
                .ElevPerT = law["elev_per_t"].get<double>(),
                .OceanFloorKm = law["ocean_floor_km"].get<double>(),
                .LandEpsKm = law["land_eps_km"].get<double>(),
            };
            index.LawFromCapture = true;
        }

        if (json.contains("elevation_file"))
        {
            index.ElevationFile = std::filesystem::path(json["elevation_file"].get<std::string>());
        }

        if (json.contains("ocean_elev_file"))
        {
            if (!json.contains("ocean_blend_km"))
            {
                return std::unexpected(std::format("{} names ocean_elev_file but no ocean_blend_km", indexPath.string()));
            }

            index.Ocean = OceanBathymetry
            {
                .File = std::filesystem::path(json["ocean_elev_file"].get<std::string>()),
                .BlendKm = json["ocean_blend_km"].get<double>(),
            };
        }

        if (json.contains("flexure_offset_file"))
        {
            if (!json.contains("flexure_te_km") || !json.contains("flexure_gain"))
            {
                return std::unexpected(std::format("{} names flexure_offset_file but no flexure_te_km or flexure_gain",
                                                   indexPath.string()));
            }

            index.Flexure = FlexureOffset
            {
                .File = std::filesystem::path(json["flexure_offset_file"].get<std::string>()),
                .TeKm = json["flexure_te_km"].get<double>(),
                .Gain = json["flexure_gain"].get<double>(),
            };
        }

        if (json.contains("dynamic_topo_file"))
        {
            index.DynamicTopoFile = std::filesystem::path(json["dynamic_topo_file"].get<std::string>());
        }

        if (json.contains("lip_file"))
        {
            if (!json.contains("lip_scale"))
            {
                return std::unexpected(std::format("{} names lip_file but no lip_scale", indexPath.string()));
            }

            index.Basalt = FloodBasalt
            {
                .File = std::filesystem::path(json["lip_file"].get<std::string>()),
                .Scale = json["lip_scale"].get<double>(),
            };
        }

        for (const nlohmann::json& frame : json["frames"])
        {
            index.Frames.push_back(RawFrameInfo{ frame["t_my"].get<double>(), frame["sea_level_km"].get<double>() });
        }

        if (index.Frames.empty())
        {
            return std::unexpected(std::format("{} lists no frames", indexPath.string()));
        }

        return index;
    }

    std::expected<uint32_t, std::string> PickFrame(const CaptureIndex& index, double timeMy)
    {
        const double first = index.Frames.front().TimeMy;
        const double last = index.Frames.back().TimeMy;

        if (!(timeMy >= first && timeMy <= last))
        {
            return std::unexpected(std::format("--time-my={} is outside the capture ({:.4f} to {:.4f} My); frames: {}",
                                               timeMy, first, last, FrameTimeList(index)));
        }

        uint32_t best = 0u;

        for (uint32_t i = 1u; i < index.Frames.size(); ++i)
        {
            if (std::abs(index.Frames[i].TimeMy - timeMy) < std::abs(index.Frames[best].TimeMy - timeMy))
            {
                best = i;
            }
        }

        return best;
    }

    double ElevationKm(const ElevationLaw& law, double thickness_km) noexcept
    {
        return ElevationKm4(law, math::DoubleVector::Replicate(thickness_km)).x();
    }

    double BlendedElevationKm(const ElevationLaw& law, double thickness_km, double ocean_elevation_km,
                              double blend_km) noexcept
    {
        const math::DoubleVector thickness = math::DoubleVector::Replicate(thickness_km);
        const math::DoubleVector ocean = math::DoubleVector::Replicate(ocean_elevation_km);
        return BlendedElevationKm4(law, thickness, ocean, blend_km).x();
    }

    std::expected<HeightField, std::string> ImportHeightField(const CaptureIndex& index, uint32_t frame)
    {
        const double seaLevelKm = index.Frames[frame].SeaLevelKm;
        HeightField field{ .Order = index.Order, .Elevation_m = std::vector<float>(index.CellCount), .FloodBasalt_km = {} };

        if (index.Basalt.has_value())
        {
            std::expected<std::vector<float>, std::string> basalt = ReadFrame(index, index.Dir / index.Basalt->File, frame);

            if (!basalt.has_value())
            {
                return std::unexpected(basalt.error());
            }

            field.FloodBasalt_km = std::move(*basalt);
        }

        if (index.ElevationFile.has_value())
        {
            const std::expected<std::vector<float>, std::string> elevKm =
                ReadFrame(index, index.Dir / *index.ElevationFile, frame);

            if (!elevKm.has_value())
            {
                return std::unexpected(elevKm.error());
            }

            const math::DoubleVector seaLevel = math::DoubleVector::Replicate(seaLevelKm);

            // the cell count is 12 * 4^order, so four lanes cover it with no tail
            for (uint64_t cell = 0u; cell < index.CellCount; cell += 4u)
            {
                const math::DoubleVector elevationKm = math::DoubleVector::LoadFloat(elevKm->data() + cell);
                ((elevationKm - seaLevel) * k_MetresPerKm).StoreFloat(field.Elevation_m.data() + cell);
            }

            return field;
        }

        const std::expected<std::vector<float>, std::string> thickness_km =
            ReadFrame(index, index.Dir / "T_frames.f32", frame);

        if (!thickness_km.has_value())
        {
            return std::unexpected(thickness_km.error());
        }

        std::vector<float> ocean_km;

        if (index.Ocean.has_value())
        {
            std::expected<std::vector<float>, std::string> ocean = ReadFrame(index, index.Dir / index.Ocean->File, frame);

            if (!ocean.has_value())
            {
                return std::unexpected(ocean.error());
            }

            ocean_km = std::move(*ocean);
        }

        std::vector<float> flexure_km;

        if (index.Flexure.has_value())
        {
            std::expected<std::vector<float>, std::string> flexure =
                ReadFrame(index, index.Dir / index.Flexure->File, frame);

            if (!flexure.has_value())
            {
                return std::unexpected(flexure.error());
            }

            flexure_km = std::move(*flexure);
        }

        std::vector<float> dyn_topo_km;

        if (index.DynamicTopoFile.has_value())
        {
            std::expected<std::vector<float>, std::string> dynTopo =
                ReadFrame(index, index.Dir / *index.DynamicTopoFile, frame);

            if (!dynTopo.has_value())
            {
                return std::unexpected(dynTopo.error());
            }

            dyn_topo_km = std::move(*dynTopo);
        }

        const math::DoubleVector seaLevel = math::DoubleVector::Replicate(seaLevelKm);
        // local copies, so the stores below cannot alias them and force a reload per pass
        const ElevationLaw law = index.Law;
        const double blendKm = index.Ocean.has_value() ? index.Ocean->BlendKm : 0.0;

        for (uint64_t cell = 0u; cell < index.CellCount; cell += 4u)
        {
            const math::DoubleVector t = math::DoubleVector::LoadFloat(thickness_km->data() + cell);
            math::DoubleVector elevationKm = ocean_km.empty()
                ? ElevationKm4(law, t)
                : BlendedElevationKm4(law, t, math::DoubleVector::LoadFloat(ocean_km.data() + cell), blendKm);

            if (!flexure_km.empty())
            {
                elevationKm += math::DoubleVector::LoadFloat(flexure_km.data() + cell);
            }

            if (!dyn_topo_km.empty())
            {
                elevationKm += math::DoubleVector::LoadFloat(dyn_topo_km.data() + cell);
            }

            ((elevationKm - seaLevel) * k_MetresPerKm).StoreFloat(field.Elevation_m.data() + cell);
        }

        return field;
    }

    std::vector<float> FaceLayersWithApron(uint32_t order, std::span<const float> values)
    {
        const int32_t side = 1 << order;
        const int32_t padded = side + 2;
        std::vector<float> layers(size_t{ geo::k_HealpixFaceCount } * padded * padded);

        // a nested index inside a face is SpreadBits(x) | SpreadBits(y) << 1, so one table serves both axes
        std::vector<int32_t> spread(side);

        for (int32_t i = 0; i < side; ++i)
        {
            spread[i] = static_cast<int32_t>(math::SpreadBits(static_cast<uint32_t>(i)));
        }

        for (uint32_t face = 0u; face < geo::k_HealpixFaceCount; ++face)
        {
            const float* faceValues = values.data() + size_t{ face } * side * side;
            float* layer = layers.data() + size_t{ face } * padded * padded;

            for (int32_t y = 0; y < side; ++y)
            {
                const int32_t rowBits = spread[y] << 1;
                const math::IntVector8 rowLanes = math::IntVector8::Replicate(rowBits);
                float* row = layer + (y + 1) * padded + 1;
                int32_t x = 0;

                for (; x + 8 <= side; x += 8)
                {
                    const math::IntVector8 cells = math::IntVector8::Load(spread.data() + x) | rowLanes;
                    math::FloatVector8::Gather(faceValues, cells).Store(row + x);
                }

                // only faces narrower than one vector (orders 0 to 2) get here
                for (; x < side; ++x)
                {
                    row[x] = faceValues[spread[x] | rowBits];
                }
            }

            for (int32_t py = 0; py < padded; ++py)
            {
                // the first and last rows are all apron, the others only at their two ends
                const int32_t step = (py == 0 || py == padded - 1) ? 1 : side + 1;

                for (int32_t px = 0; px < padded; px += step)
                {
                    layer[py * padded + px] = ApronTexel(values, order, face, px, py);
                }
            }
        }

        return layers;
    }
}
