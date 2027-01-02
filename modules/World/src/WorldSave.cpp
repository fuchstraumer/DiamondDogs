#include "world/WorldSave.hpp"
#include "io/TextFile.hpp"
#include "math/MathDouble.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/VerityIds.hpp"
#include "world/WorldTypes.hpp"
#include <charconv>
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace
{
    using Json = nlohmann::json;

    constexpr uint64_t k_WorldSaveSchemaHash = foundation::reflect::SchemaHash<world::WorldSaveState>();

    std::string FormatSchemaHash(uint64_t hash)
    {
        return std::format("{:016x}", hash);
    }

    bool ParseSchemaHashHex(std::string_view text, uint64_t& out_hash) noexcept
    {
        if (text.size() != 16u)
        {
            return false;
        }

        uint64_t value = 0u;
        const char* const begin = text.data();
        const char* const end = begin + text.size();
        const std::from_chars_result parsed = std::from_chars(begin, end, value, 16);

        if (parsed.ec != std::errc{} || parsed.ptr != end)
        {
            return false;
        }

        out_hash = value;
        return true;
    }

    bool IsFinitePose(const world::CameraPose& pose) noexcept
    {
        if (!std::isfinite(pose.Position.x) ||
            !std::isfinite(pose.Position.y) ||
            !std::isfinite(pose.Position.z))
        {
            return false;
        }

        return std::isfinite(pose.YawDeg) && std::isfinite(pose.PitchDeg);
    }

    bool IsValidSaveState(const world::WorldSaveState& state) noexcept
    {
        if (!IsFinitePose(state.Pose))
        {
            return false;
        }

        return std::isfinite(state.TimeOfDayHours) &&
               state.TimeOfDayHours >= 0.0f &&
               state.TimeOfDayHours <= 24.0f;
    }

    bool ReadDouble3(const Json& node, math::Double3& out_value)
    {
        if (!node.is_object())
        {
            return false;
        }

        const auto xIt = node.find("x");
        const auto yIt = node.find("y");
        const auto zIt = node.find("z");

        if (xIt == node.end() || yIt == node.end() || zIt == node.end() ||
            !xIt->is_number() || !yIt->is_number() || !zIt->is_number())
        {
            return false;
        }

        out_value.x = xIt->get<double>();
        out_value.y = yIt->get<double>();
        out_value.z = zIt->get<double>();
        return true;
    }
}

namespace world
{
std::string_view ToString(WorldSaveError error) noexcept
{
    switch (error)
    {
    case WorldSaveError::Invalid:
        return "Invalid";
    case WorldSaveError::Success:
        return "Success";
    case WorldSaveError::IoFailed:
        return "IoFailed";
    case WorldSaveError::InvalidJson:
        return "InvalidJson";
    case WorldSaveError::SchemaHashMismatch:
        return "SchemaHashMismatch";
    case WorldSaveError::InvalidData:
        return "InvalidData";
    }

    return "Unknown";
}

WorldSaveError SaveWorldState(const std::filesystem::path& path, const WorldSaveState& state)
{
    if (!IsValidSaveState(state))
    {
        return WorldSaveError::InvalidData;
    }

    Json root;
    root["schemaHash"] = FormatSchemaHash(k_WorldSaveSchemaHash);
    root["levelId"] = state.LevelId.IsValid() ? state.LevelId.ToUuidString() : std::string{};
    root["pose"] = Json
    {
        {
            "position",
            Json
            {
                { "x", state.Pose.Position.x },
                { "y", state.Pose.Position.y },
                { "z", state.Pose.Position.z },
            },
        },
        { "yawDeg", state.Pose.YawDeg },
        { "pitchDeg", state.Pose.PitchDeg },
    };
    root["timeOfDayHours"] = state.TimeOfDayHours;

    std::string text = root.dump(4);
    text.push_back('\n');

    if (!foundation::io::ReplaceTextFile(path, text))
    {
        return WorldSaveError::IoFailed;
    }

    return WorldSaveError::Success;
}

std::expected<WorldSaveState, WorldSaveError> LoadWorldState(const std::filesystem::path& path)
{
    const std::optional<std::string> text = foundation::io::ReadTextFile(path);

    if (!text.has_value())
    {
        return std::unexpected{ WorldSaveError::IoFailed };
    }

    const Json root = Json::parse(text->begin(), text->end(), nullptr, false);

    if (root.is_discarded() || !root.is_object())
    {
        return std::unexpected{ WorldSaveError::InvalidJson };
    }

    const auto hashIt = root.find("schemaHash");

    if (hashIt == root.end() || !hashIt->is_string())
    {
        return std::unexpected{ WorldSaveError::SchemaHashMismatch };
    }

    uint64_t fileHash = 0u;

    if (!ParseSchemaHashHex(hashIt->get_ref<const std::string&>(), fileHash) || fileHash != k_WorldSaveSchemaHash)
    {
        return std::unexpected{ WorldSaveError::SchemaHashMismatch };
    }

    WorldSaveState state{};

    const auto levelIdIt = root.find("levelId");

    if (levelIdIt == root.end() || !levelIdIt->is_string())
    {
        return std::unexpected{ WorldSaveError::InvalidData };
    }

    const std::string& levelIdText = levelIdIt->get_ref<const std::string&>();

    if (!levelIdText.empty())
    {
        const std::optional<vy::AssetId> parsedId = vy::ParseAssetId(levelIdText);

        if (!parsedId.has_value())
        {
            return std::unexpected{ WorldSaveError::InvalidData };
        }

        state.LevelId = *parsedId;
    }

    const auto poseIt = root.find("pose");

    if (poseIt == root.end() || !poseIt->is_object())
    {
        return std::unexpected{ WorldSaveError::InvalidData };
    }

    const auto posIt = poseIt->find("position");
    const auto yawIt = poseIt->find("yawDeg");
    const auto pitchIt = poseIt->find("pitchDeg");

    if (posIt == poseIt->end() || yawIt == poseIt->end() || pitchIt == poseIt->end())
    {
        return std::unexpected{ WorldSaveError::InvalidData };
    }

    if (!ReadDouble3(*posIt, state.Pose.Position) || !yawIt->is_number() || !pitchIt->is_number())
    {
        return std::unexpected{ WorldSaveError::InvalidData };
    }

    state.Pose.YawDeg = yawIt->get<float>();
    state.Pose.PitchDeg = pitchIt->get<float>();

    const auto timeIt = root.find("timeOfDayHours");

    if (timeIt == root.end() || !timeIt->is_number())
    {
        return std::unexpected{ WorldSaveError::InvalidData };
    }

    state.TimeOfDayHours = timeIt->get<float>();

    if (!IsValidSaveState(state))
    {
        return std::unexpected{ WorldSaveError::InvalidData };
    }

    return state;
}
}
