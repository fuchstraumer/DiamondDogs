#include "verity/VerityAssets.hpp"
#include "DescriptorFile.hpp"
#include "DocumentJson.hpp"
#include "GraphDocument.hpp"
#include "GraphDocumentTypes.hpp"
#include "PlanetDescriptor.hpp"
#include "PlanetDescriptor.reflect.hpp"
#include "SeaState.reflect.hpp"
#include "SeaStateData.hpp"
#include "io/TextFile.hpp"
#include "reflect/SchemaHash.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetValidator.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace vy
{
namespace
{
    using Json = nlohmann::json;

    // Pinned BLAKE3 SchemaHash literals so editing either struct without bumping SchemaVersion fails at compile time.
    constexpr uint64_t k_SeaStateSchemaHashV1 = 13893123821588145656ull;
    constexpr uint64_t k_PlanetDescriptorSchemaHashV3 = 5622811046534107305ull;

    // Version 2 added the controls of the tectonics. A world of version 1 has none.
    bool AddPlanetControls(std::string& json_data, std::string& error_message)
    {
        Json data = Json::parse(json_data, nullptr, false);

        if (!data.is_object())
        {
            error_message = "the planet descriptor is not a JSON object";
            return false;
        }

        if (!data.contains("Controls"))
        {
            data["Controls"] = Json{ { "Land", nullptr }, { "Relief", nullptr }, { "Patchwork", nullptr }, { "Volcanoes", nullptr } };
        }

        json_data = data.dump();

        return true;
    }

    // Version 3 added the control Dryness. A world of version 2 does not set it.
    bool AddDryness(std::string& json_data, std::string& error_message)
    {
        Json data = Json::parse(json_data, nullptr, false);

        if (!data.is_object() || !data.contains("Controls") || !data["Controls"].is_object())
        {
            error_message = "the planet descriptor has no controls";
            return false;
        }

        if (!data["Controls"].contains("Dryness"))
        {
            data["Controls"]["Dryness"] = nullptr;
        }

        json_data = data.dump();

        return true;
    }

    void ValidatePlanetDescriptorHook(const void* value, std::vector<VerityDiagnostic>& diagnostics)
    {
        if (value == nullptr)
        {
            return;
        }

        const planet::PlanetDescriptor& descriptor = *static_cast<const planet::PlanetDescriptor*>(value);
        const std::vector<planet::DescriptorIssue> issues = planet::FindDescriptorIssues(descriptor);

        for (const planet::DescriptorIssue& issue : issues)
        {
            const VerityCode code =
                issue.Kind == planet::DescriptorIssueKind::OutOfRange ? VerityCode::FieldOutOfRange
                                                                      : VerityCode::ParseError;
            diagnostics.push_back(VerityDiagnostic
            {
                .Severity = DiagnosticSeverity::Error,
                .Code = code,
                .Path = issue.Field,
                .Message = issue.Message,
            });
        }
    }

    AdoptResult FailAdopt(VerityCode code, std::string path, std::string message)
    {
        AdoptResult result;
        result.Code = code;
        result.Diagnostics.push_back(VerityDiagnostic
        {
            .Severity = DiagnosticSeverity::Error,
            .Code = code,
            .Path = std::move(path),
            .Message = std::move(message),
        });
        return result;
    }

    struct SplitLogicalPath
    {
        std::string Directory;
        std::string Slug;
        std::string Normalized;
    };

    SplitLogicalPath NormalizeAndSplitLogicalPath(std::string_view logical_path,
                                                  const std::filesystem::path& source_path)
    {
        std::string raw = logical_path.empty() ? source_path.stem().string() : std::string{ logical_path };
        std::ranges::replace(raw, '\\', '/');

        while (!raw.empty() && raw.front() == '/')
        {
            raw.erase(raw.begin());
        }

        while (!raw.empty() && raw.back() == '/')
        {
            raw.pop_back();
        }

        const size_t lastSlash = raw.rfind('/');
        std::string dir;
        std::string leaf = raw;

        if (lastSlash != std::string::npos)
        {
            dir = raw.substr(0u, lastSlash);
            leaf = raw.substr(lastSlash + 1u);
        }

        const std::string slug = SanitizeSlug(leaf);
        const std::string normalized = dir.empty() ? slug : dir + "/" + slug;

        return SplitLogicalPath
        {
            .Directory = std::move(dir),
            .Slug = slug,
            .Normalized = normalized,
        };
    }

    bool WriteAdoptedDocument(const AssetDocument& document,
                              const SplitLogicalPath& path_info,
                              std::string_view short_type,
                              const std::filesystem::path& project_root,
                              AdoptResult& out_result)
    {
        const AssetWriteResult written = WriteAssetDocument(document);

        if (!written.Succeeded())
        {
            out_result.Code = written.Code;
            out_result.Diagnostics = written.Diagnostics;
            return false;
        }

        const std::string fileName = MakeAssetFileName(path_info.Slug, document.Header.Id, short_type);
        const std::filesystem::path outputDir =
            path_info.Directory.empty() ? (project_root / "assets")
                                        : (project_root / "assets" / path_info.Directory);

        std::error_code dirEc;
        std::filesystem::create_directories(outputDir, dirEc);

        if (dirEc)
        {
            out_result = FailAdopt(VerityCode::BlobIoError,
                                   outputDir.string(),
                                   "Failed to create asset directory: " + dirEc.message());
            return false;
        }

        const std::filesystem::path outputPath = outputDir / fileName;

        if (!foundation::io::ReplaceTextFile(outputPath, written.JsonText))
        {
            out_result = FailAdopt(VerityCode::BlobIoError,
                                   outputPath.string(),
                                   "Failed to write adopted asset file.");
            return false;
        }

        out_result.Code = VerityCode::Success;
        out_result.Id = document.Header.Id;
        out_result.AssetType = document.Header.Type;
        out_result.LogicalPath = path_info.Normalized;
        out_result.OutputPath = outputPath;
        return true;
    }

    bool ParseNumericObjectId(const std::string& key, uint64_t& out_id) noexcept
    {
        if (key.empty() || key.front() < '0' || key.front() > '9')
        {
            return false;
        }

        uint64_t value = 0u;
        const char* const begin = key.data();
        const char* const end = begin + key.size();
        const std::from_chars_result parsed = std::from_chars(begin, end, value);

        if (parsed.ec != std::errc{} || parsed.ptr != end)
        {
            return false;
        }

        out_id = value;
        return true;
    }
} // namespace

RegisterResult RegisterBuiltinAssetTypes(TypeRegistry& registry)
{
    TypeRegistrationSpec graphSpec;
    graphSpec.Name = std::string{ k_NoiseGraphTypeName };
    graphSpec.ShortType = std::string{ k_NoiseGraphShortType };
    graphSpec.SchemaVersion = 1;
    graphSpec.Storage = StorageKind::Leaf;
    graphSpec.AllowPrototype = false;
    graphSpec.NonCookObjectFields = { "x", "y" };
    const RegisterResult graphResult = registry.RegisterObjectType(std::move(graphSpec));

    if (!graphResult.Succeeded())
    {
        return graphResult;
    }

    TypeRegistrationSpec seaSpec;
    seaSpec.Name = std::string{ k_SeaStateTypeName };
    seaSpec.ShortType = std::string{ k_SeaStateShortType };
    seaSpec.SchemaVersion = 1;
    seaSpec.Storage = StorageKind::Leaf;
    const RegisterResult seaResult =
        registry.Register<ocean::SeaState, k_SeaStateSchemaHashV1>(std::move(seaSpec));

    if (!seaResult.Succeeded())
    {
        return seaResult;
    }

    TypeRegistrationSpec planetSpec;
    planetSpec.Name = std::string{ k_PlanetDescriptorTypeName };
    planetSpec.ShortType = std::string{ k_PlanetDescriptorShortType };
    planetSpec.SchemaVersion = 3;
    planetSpec.Migrations.push_back(JsonMigrationStep{ .FromVersion = 1, .ToVersion = 2, .Migrate = &AddPlanetControls });
    planetSpec.Migrations.push_back(JsonMigrationStep{ .FromVersion = 2, .ToVersion = 3, .Migrate = &AddDryness });
    planetSpec.Storage = StorageKind::Leaf;
    planetSpec.Validator = &ValidatePlanetDescriptorHook;
    return registry.Register<planet::PlanetDescriptor, k_PlanetDescriptorSchemaHashV3>(std::move(planetSpec));
}

std::string ConvertLegacyGraphDocumentJsonToNoiseGraphData(std::string_view legacy_json,
                                                             std::string& error_message)
{
    const Json root = Json::parse(legacy_json.begin(), legacy_json.end(), nullptr, false);

    if (root.is_discarded() || !root.is_object())
    {
        error_message = "Legacy graph document is not a valid JSON object.";
        return {};
    }

    const auto dataIt = root.find("data");

    if (dataIt == root.end() || !dataIt->is_object())
    {
        error_message = "Legacy graph document has no 'data' object.";
        return {};
    }

    const auto nodesIt = dataIt->find("nodes");

    if (nodesIt == dataIt->end() || !nodesIt->is_array())
    {
        error_message = "Legacy graph document has no 'data.nodes' array.";
        return {};
    }

    Json outData = Json::object();
    const auto settingsIt = dataIt->find("settings");

    if (settingsIt != dataIt->end() && settingsIt->is_object())
    {
        outData["settings"] = *settingsIt;
    }

    Json objects = Json::object();

    for (const Json& node : *nodesIt)
    {
        if (!node.is_object())
        {
            error_message = "Graph node entry is not a JSON object.";
            return {};
        }

        const auto idIt = node.find("id");

        if (idIt == node.end() || !idIt->is_number_unsigned())
        {
            error_message = "Graph node entry has no unsigned integer 'id'.";
            return {};
        }

        Json entry = node;
        entry.erase("id");
        objects[std::to_string(idIt->get<uint64_t>())] = std::move(entry);
    }

    outData["objects"] = std::move(objects);
    return outData.dump();
}

std::string ConvertNoiseGraphDataToLegacyGraphDocumentJson(std::string_view data_json,
                                                             std::string& error_message)
{
    const Json data = Json::parse(data_json.begin(), data_json.end(), nullptr, false);

    if (data.is_discarded() || !data.is_object())
    {
        error_message = "noise.Graph data is not a valid JSON object.";
        return {};
    }

    const auto objectsIt = data.find("objects");

    if (objectsIt == data.end() || !objectsIt->is_object())
    {
        error_message = "noise.Graph data has no 'objects' map.";
        return {};
    }

    struct NumberedNode
    {
        uint64_t Id{ 0u };
        Json Body;
    };

    std::vector<NumberedNode> sorted;
    sorted.reserve(objectsIt->size());

    for (auto it = objectsIt->begin(); it != objectsIt->end(); ++it)
    {
        uint64_t id = 0u;

        if (!ParseNumericObjectId(it.key(), id) || !it.value().is_object())
        {
            error_message = "noise.Graph object entry '" + it.key() + "' has an invalid id or body.";
            return {};
        }

        Json body = it.value();
        body["id"] = id;
        sorted.push_back(NumberedNode{ .Id = id, .Body = std::move(body) });
    }

    std::ranges::sort(sorted, {}, &NumberedNode::Id);

    Json legacyData = Json::object();
    const auto settingsIt = data.find("settings");

    if (settingsIt != data.end() && settingsIt->is_object())
    {
        legacyData["settings"] = *settingsIt;
    }

    Json nodes = Json::array();

    for (NumberedNode& item : sorted)
    {
        nodes.push_back(std::move(item.Body));
    }

    legacyData["nodes"] = std::move(nodes);

    Json root = Json::object();
    root["schema"] = std::string{ graphdoc::k_DocumentSchema };
    root["version"] = graphdoc::k_DocumentVersion;
    root["data"] = std::move(legacyData);

    return root.dump();
}

AssetWriteResult WriteNoiseGraphAsset(const AssetHeader& header, const graphdoc::GraphDocument& document)
{
    const std::expected<std::string, graphdoc::FileProblem> legacy = graphdoc::WriteDocumentJson(document);

    if (!legacy.has_value())
    {
        AssetWriteResult failed;
        failed.Code = VerityCode::ParseError;
        failed.Diagnostics.push_back(VerityDiagnostic
        {
            .Severity = DiagnosticSeverity::Error,
            .Code = VerityCode::ParseError,
            .Path = {},
            .Message = legacy.error().Message,
        });
        return failed;
    }

    std::string error;
    std::string dataJson = ConvertLegacyGraphDocumentJsonToNoiseGraphData(*legacy, error);

    if (dataJson.empty())
    {
        AssetWriteResult failed;
        failed.Code = VerityCode::ParseError;
        failed.Diagnostics.push_back(VerityDiagnostic
        {
            .Severity = DiagnosticSeverity::Error,
            .Code = VerityCode::ParseError,
            .Path = "data",
            .Message = std::move(error),
        });
        return failed;
    }

    AssetDocument asset;
    asset.Header = header;
    asset.Header.Type = std::string{ k_NoiseGraphTypeName };
    asset.Header.SchemaVersion = 1;
    asset.DataJson = std::move(dataJson);

    return WriteAssetDocument(asset);
}

graphdoc::DocumentRead ReadNoiseGraphAsset(const AssetDocument& document,
                                           const cc::KindRegistry& registry,
                                           const graphdoc::GraphSettings& defaults)
{
    std::string error;
    const std::string legacyJson = ConvertNoiseGraphDataToLegacyGraphDocumentJson(document.DataJson, error);

    if (legacyJson.empty())
    {
        graphdoc::DocumentRead failed;
        failed.Problems.push_back(graphdoc::FileProblem
        {
            .Kind = graphdoc::FileProblemKind::Malformed,
            .Node = {},
            .Message = std::move(error),
        });
        return failed;
    }

    return graphdoc::ReadDocumentJson(legacyJson, registry, defaults);
}

AdoptResult AdoptLegacyFile(const std::filesystem::path& source_path,
                            const std::filesystem::path& project_root,
                            std::string_view logical_path,
                            const TypeRegistry& registry)
{
    const std::optional<std::string> rawText = foundation::io::ReadTextFile(source_path);

    if (!rawText.has_value())
    {
        return FailAdopt(VerityCode::BlobIoError,
                         source_path.string(),
                         "Cannot read legacy source file.");
    }

    const Json root = Json::parse(rawText->begin(), rawText->end(), nullptr, false);

    if (root.is_discarded() || !root.is_object())
    {
        return FailAdopt(VerityCode::ParseError,
                         source_path.string(),
                         "Legacy source file is not a valid JSON object.");
    }

    const auto schemaIt = root.find("schema");

    if (schemaIt == root.end() || !schemaIt->is_string())
    {
        return FailAdopt(VerityCode::InvalidHeader,
                         "schema",
                         "Legacy source file has no string 'schema' field.");
    }

    const std::string& schema = schemaIt->get_ref<const std::string&>();
    const SplitLogicalPath pathInfo = NormalizeAndSplitLogicalPath(logical_path, source_path);

    AssetHeader header;
    header.FormatVersion = 1;
    header.SchemaVersion = 1;
    header.Id = GenerateAssetId();
    header.Name = pathInfo.Slug;

    AdoptResult result;

    if (schema == graphdoc::k_DocumentSchema)
    {
        if (registry.FindByName(k_NoiseGraphTypeName) == nullptr)
        {
            return FailAdopt(VerityCode::UnknownAssetType, "type", "noise.Graph is not registered.");
        }

        std::string error;
        std::string dataJson = ConvertLegacyGraphDocumentJsonToNoiseGraphData(*rawText, error);

        if (dataJson.empty())
        {
            return FailAdopt(VerityCode::ParseError, "data", std::move(error));
        }

        header.Type = std::string{ k_NoiseGraphTypeName };
        AssetDocument document;
        document.Header = std::move(header);
        document.DataJson = std::move(dataJson);
        WriteAdoptedDocument(document, pathInfo, k_NoiseGraphShortType, project_root, result);
        return result;
    }

    if (schema == k_PlanetDescriptorTypeName)
    {
        const RegisteredType* planetType = registry.FindByName(k_PlanetDescriptorTypeName);

        if (planetType == nullptr)
        {
            return FailAdopt(VerityCode::UnknownAssetType,
                             "type",
                             "planet.PlanetDescriptor is not registered.");
        }

        const planet::DescriptorResult parsed = planet::ParsePlanetDescriptor(*rawText);

        if (!parsed.Succeeded())
        {
            result.Code = VerityCode::ParseError;

            for (const planet::DescriptorIssue& issue : parsed.Issues)
            {
                result.Diagnostics.push_back(VerityDiagnostic
                {
                    .Severity = DiagnosticSeverity::Error,
                    .Code = issue.Kind == planet::DescriptorIssueKind::OutOfRange
                                ? VerityCode::FieldOutOfRange
                                : VerityCode::ParseError,
                    .Path = issue.Field,
                    .Message = issue.Message,
                });
            }

            return result;
        }

        header.Type = std::string{ k_PlanetDescriptorTypeName };
        header.SchemaVersion = planetType->SchemaVersion;
        header.Name = parsed.Descriptor.Name.empty() ? pathInfo.Slug : parsed.Descriptor.Name;

        const EncodeDataResult encoded = EncodeTypedDataErased(
            foundation::reflect::GetTypeInfo<planet::PlanetDescriptor>(),
            &parsed.Descriptor);

        if (!encoded.Succeeded())
        {
            result.Code = encoded.Code;
            result.Diagnostics = encoded.Diagnostics;
            return result;
        }

        AssetDocument document;
        document.Header = std::move(header);
        document.DataJson = encoded.DataJson;
        WriteAdoptedDocument(document, pathInfo, k_PlanetDescriptorShortType, project_root, result);
        return result;
    }

    if (schema == k_SeaStateTypeName)
    {
        if (registry.FindByName(k_SeaStateTypeName) == nullptr)
        {
            return FailAdopt(VerityCode::UnknownAssetType, "type", "ocean.SeaState is not registered.");
        }

        const auto dataIt = root.find("data");

        if (dataIt == root.end() || !dataIt->is_object())
        {
            return FailAdopt(VerityCode::ParseError, "data", "SeaState file has no 'data' object.");
        }

        ocean::SeaState state{};
        std::vector<AssetRefRecord> refs;
        std::vector<BlobRef> blobs;
        std::vector<VerityDiagnostic> diagnostics;
        const VerityCode decoded = DecodeTypedDataErased(
            foundation::reflect::GetTypeInfo<ocean::SeaState>(),
            &state,
            dataIt->dump(),
            refs,
            blobs,
            diagnostics);

        if (decoded != VerityCode::Success)
        {
            result.Code = decoded;
            result.Diagnostics = std::move(diagnostics);
            return result;
        }

        ValidateTypedValueErased(foundation::reflect::GetTypeInfo<ocean::SeaState>(), &state, diagnostics);

        for (const VerityDiagnostic& diag : diagnostics)
        {
            if (diag.Severity == DiagnosticSeverity::Error)
            {
                result.Code = diag.Code;
                result.Diagnostics = std::move(diagnostics);
                return result;
            }
        }

        const EncodeDataResult encoded = EncodeTypedDataErased(
            foundation::reflect::GetTypeInfo<ocean::SeaState>(),
            &state);

        if (!encoded.Succeeded())
        {
            result.Code = encoded.Code;
            result.Diagnostics = encoded.Diagnostics;
            return result;
        }

        header.Type = std::string{ k_SeaStateTypeName };
        AssetDocument document;
        document.Header = std::move(header);
        document.DataJson = encoded.DataJson;
        WriteAdoptedDocument(document, pathInfo, k_SeaStateShortType, project_root, result);
        return result;
    }

    return FailAdopt(VerityCode::UnknownAssetType,
                     "schema",
                     "Unsupported legacy schema '" + schema + "'.");
}
} // namespace vy
