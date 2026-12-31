#include "AssetKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "ScratchFolder.hpp"
#include "SourceKind.hpp"
#include "SourceTable.hpp"
#include "ToolKind.hpp"
#include "ToolTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/SnapshotCook.hpp"
#include <gtest/gtest.h>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace snapshotcooktest
{
struct Preset
{
    int32_t Gain{ 1 };
    int32_t Bias{ 0 };
};

struct Preview
{
    int32_t Mode{ 0 };
};

struct Composite
{
    int32_t Scale{ 1 };
    vy::Ref<Preset> PresetRef{};
    vy::Link<Preview> PreviewLink{};
    vy::BlobRef DataBlob{};
};

struct CompositeValues
{
    int32_t Scale{ 1 };
};

struct DiamondNode
{
    int32_t Weight{ 1 };
    std::vector<vy::Ref<DiamondNode>> Deps;
};

struct LayoutNode
{
    int32_t Gain{ 1 };
    float X{ 0.0f };
    float Y{ 0.0f };
};

struct LayoutPreset
{
    int32_t Scale{ 1 };
    LayoutNode Primary;
    std::vector<LayoutNode> Nodes;
};

struct CombineParams
{
};

constexpr std::string_view k_PresetType{ "snapshotcooktest.Preset" };
constexpr std::string_view k_PreviewType{ "snapshotcooktest.Preview" };
constexpr std::string_view k_CompositeType{ "snapshotcooktest.Composite" };
constexpr std::string_view k_DiamondType{ "snapshotcooktest.DiamondNode" };
constexpr std::string_view k_LayoutPresetType{ "snapshotcooktest.LayoutPreset" };
} // namespace snapshotcooktest

namespace foundation::reflect
{
template<>
struct Describe<snapshotcooktest::Preset>
{
    using T = snapshotcooktest::Preset;

    static constexpr std::string_view Name = snapshotcooktest::k_PresetType;
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Gain", &T::Gain },
        Field<T, int32_t>{ "Bias", &T::Bias },
    };
};

template<>
struct Describe<snapshotcooktest::Preview>
{
    using T = snapshotcooktest::Preview;

    static constexpr std::string_view Name = snapshotcooktest::k_PreviewType;
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Mode", &T::Mode },
    };
};

template<>
struct Describe<snapshotcooktest::Composite>
{
    using T = snapshotcooktest::Composite;

    static constexpr std::string_view Name = snapshotcooktest::k_CompositeType;
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Scale", &T::Scale },
        Field<T, vy::Ref<snapshotcooktest::Preset>>{ "PresetRef", &T::PresetRef },
        Field<T, vy::Link<snapshotcooktest::Preview>>{ "PreviewLink", &T::PreviewLink },
        Field<T, vy::BlobRef>{ "DataBlob", &T::DataBlob },
    };
};

template<>
struct Describe<snapshotcooktest::CompositeValues>
{
    using T = snapshotcooktest::CompositeValues;

    static constexpr std::string_view Name = snapshotcooktest::k_CompositeType;
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Scale", &T::Scale },
    };
};

template<>
struct Describe<snapshotcooktest::DiamondNode>
{
    using T = snapshotcooktest::DiamondNode;

    static constexpr std::string_view Name = snapshotcooktest::k_DiamondType;
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Weight", &T::Weight },
        Field<T, std::vector<vy::Ref<snapshotcooktest::DiamondNode>>>{ "Deps", &T::Deps },
    };
};

template<>
struct Describe<snapshotcooktest::LayoutNode>
{
    using T = snapshotcooktest::LayoutNode;

    static constexpr std::string_view Name = "snapshotcooktest.LayoutNode";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Gain", &T::Gain },
        Field<T, float>{ "X", &T::X, FieldMetadata{ .NonCook = true } },
        Field<T, float>{ "Y", &T::Y, FieldMetadata{ .NonCook = true } },
    };
};

template<>
struct Describe<snapshotcooktest::LayoutPreset>
{
    using T = snapshotcooktest::LayoutPreset;

    static constexpr std::string_view Name = snapshotcooktest::k_LayoutPresetType;
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Scale", &T::Scale },
        Field<T, snapshotcooktest::LayoutNode>{ "Primary", &T::Primary },
        Field<T, std::vector<snapshotcooktest::LayoutNode>>{ "Nodes", &T::Nodes },
    };
};

template<>
struct Describe<snapshotcooktest::CombineParams>
{
    static constexpr std::string_view Name = "snapshotcooktest.CombineParams";
    static constexpr std::tuple<> Fields{};
};
} // namespace foundation::reflect

namespace
{
struct CombineKind
{
    static constexpr std::string_view Name{ "test.SnapshotCookCombine" };
    static constexpr uint32_t Version{ 1 };
    using Params = snapshotcooktest::CombineParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Params", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Asset" },
        cc::Slot{ "Preset", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Asset" },
        cc::Slot{ "Data", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "Tool", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, cc::k_ToolPayload },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Combined", cc::ArtifactKind::CpuBytes, "" },
    };

    static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        const std::expected<snapshotcooktest::CompositeValues, std::vector<cc::Diagnostic>> composite =
            cc::DecodeAsset<snapshotcooktest::CompositeValues>(inputs.Get(0));

        if (!composite.has_value())
        {
            for (const cc::Diagnostic& diagnostic : composite.error())
            {
                context.Report(diagnostic);
            }

            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        const std::expected<snapshotcooktest::Preset, std::vector<cc::Diagnostic>> preset =
            cc::DecodeAsset<snapshotcooktest::Preset>(inputs.Get(1));

        if (!preset.has_value())
        {
            for (const cc::Diagnostic& diagnostic : preset.error())
            {
                context.Report(diagnostic);
            }

            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        const std::span<const std::byte> blobBytes = inputs.Get(2).ReadBytes();
        const std::string blobText{ reinterpret_cast<const char*>(blobBytes.data()), blobBytes.size() };
        const std::optional<foundation::content::BlobKey> toolKey = cc::ReadToolArtifact(inputs.Get(3));

        if (!toolKey.has_value())
        {
            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        const std::string summary =
            "Gain=" + std::to_string(preset->Gain) +
            ";Bias=" + std::to_string(preset->Bias) +
            ";Scale=" + std::to_string(composite->Scale) +
            ";Blob=" + blobText +
            ";Tool=1";

        cc::Artifact output;
        output.Kind = cc::ArtifactKind::CpuBytes;
        output.Bytes.resize(summary.size());

        for (size_t index = 0; index < summary.size(); ++index)
        {
            output.Bytes[index] = static_cast<std::byte>(summary[index]);
        }

        context.SetOutput(0, std::move(output));
        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }
};

class TempDir
{
public:
    explicit TempDir(std::string_view prefix)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() / (std::string{ prefix } + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root / "assets", ec);
        std::filesystem::create_directories(root / "blobs", ec);
        std::filesystem::create_directories(root / "tool", ec);
        std::filesystem::create_directories(root / "scratch", ec);
    }

    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    [[nodiscard]] const std::filesystem::path& Path() const noexcept
    {
        return root;
    }

private:
    std::filesystem::path root;
};

struct CompositeRuleData
{
    cc::ToolDescription Tool;
};

vy::cook::LowerAssetResult CompositeCookRule(vy::cook::SnapshotCookBuilder& builder,
                                             const vy::cook::LoweredAsset& asset,
                                             void* user_data)
{
    vy::cook::LowerAssetResult result{};
    const auto* ruleData = static_cast<const CompositeRuleData*>(user_data);

    if (ruleData == nullptr || asset.Refs.empty() || asset.Blobs.empty())
    {
        result.Code = vy::VerityCode::InvalidOperation;
        return result;
    }

    const vy::cook::AddToolResult toolResult = builder.AddTool(ruleData->Tool);

    if (!toolResult.Succeeded())
    {
        result.Code = toolResult.Code;
        result.Diagnostics = toolResult.Diagnostics;
        return result;
    }

    cc::AuthoredNode combineNode;
    combineNode.KindName = std::string{ CombineKind::Name };
    combineNode.Params = cc::ParamsBox::Make(snapshotcooktest::CombineParams{});

    const uint32_t combineIndex = builder.AddNode(std::move(combineNode));
    builder.AddEdge(asset.AssetNodeIndex, "Content", combineIndex, "Params");
    builder.AddEdge(asset.Refs[0].TargetOutput.NodeIndex, asset.Refs[0].TargetOutput.OutputName, combineIndex, "Preset");
    builder.AddEdge(asset.Blobs[0].SourceNodeIndex, "Contents", combineIndex, "Data");
    builder.AddEdge(toolResult.NodeIndex, "Tool", combineIndex, "Tool");

    result.Code = vy::VerityCode::Success;
    result.Output = vy::cook::CookNodeOutput{ .NodeIndex = combineIndex, .OutputName = "Combined" };
    return result;
}

[[nodiscard]] std::string RunRecipeBytes(cc::RecipeId recipe,
                                         const cc::KindRegistry& kinds,
                                         cc::RecipeTable& recipes,
                                         const cc::SourceTable& sources,
                                         const cc::ToolTable& tools,
                                         cc::ScratchFolder& scratch)
{
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseTools(tools, scratch);

    std::string text;
    {
        cc::Root root{ executor };
        root.Retarget(recipe, cc::Transience::Transient);
        scheduler.Tick();
        const cc::RootView view = root.View();
        EXPECT_EQ(view.State, cc::TargetState::Succeeded);

        if (!view.Outputs.empty())
        {
            const std::span<const std::byte> bytes = executor.Artifacts().Get(view.Outputs[0]).ReadBytes();
            text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
    }

    executor.Shutdown();
    scheduler.Tick();
    return text;
}

[[nodiscard]] vy::Proposal MakeProposal(std::vector<vy::ProposalOp> ops)
{
    vy::Proposal proposal;
    proposal.Proposer = vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "cook_test" };
    proposal.Ops = std::move(ops);
    proposal.Description = "snapshot cook test";
    return proposal;
}

[[nodiscard]] vy::OpCreateAsset MakeCreateOp(const vy::AssetId& id,
                                             std::string_view type,
                                             std::string_view logical_path,
                                             std::string_view name,
                                             std::string data_json,
                                             std::optional<vy::AssetId> prototype)
{
    vy::OpCreateAsset op;
    op.Asset = id;
    op.Type = std::string{ type };
    op.LogicalPath = std::string{ logical_path };
    op.Name = std::string{ name };
    op.InitialDataJson = std::move(data_json);
    op.Prototype = prototype;
    return op;
}

[[nodiscard]] std::string WriteDummyToolFile(const std::filesystem::path& tool_dir)
{
    const std::string programName = "dummy_tool.bin";
    std::ofstream stream{ tool_dir / programName, std::ios::binary | std::ios::trunc };
    stream << "VERITY-DUMMY-TOOL-V1";
    stream.close();
    return programName;
}

[[nodiscard]] std::vector<std::byte> BytesOf(std::string_view text)
{
    std::vector<std::byte> out;
    out.resize(text.size());

    for (size_t index = 0; index < text.size(); ++index)
    {
        out[index] = static_cast<std::byte>(text[index]);
    }

    return out;
}

class SnapshotCookTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE((types.Register<snapshotcooktest::Preset,
                                    foundation::reflect::SchemaHash<snapshotcooktest::Preset>()>(
            vy::TypeRegistrationSpec
            {
                .Name = std::string{ snapshotcooktest::k_PresetType },
                .ShortType = "preset",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            }).Succeeded()));

        ASSERT_TRUE((types.Register<snapshotcooktest::Preview,
                                    foundation::reflect::SchemaHash<snapshotcooktest::Preview>()>(
            vy::TypeRegistrationSpec
            {
                .Name = std::string{ snapshotcooktest::k_PreviewType },
                .ShortType = "preview",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            }).Succeeded()));

        ASSERT_TRUE((types.Register<snapshotcooktest::Composite,
                                    foundation::reflect::SchemaHash<snapshotcooktest::Composite>()>(
            vy::TypeRegistrationSpec
            {
                .Name = std::string{ snapshotcooktest::k_CompositeType },
                .ShortType = "composite",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            }).Succeeded()));

        ASSERT_TRUE((types.Register<snapshotcooktest::DiamondNode,
                                    foundation::reflect::SchemaHash<snapshotcooktest::DiamondNode>()>(
            vy::TypeRegistrationSpec
            {
                .Name = std::string{ snapshotcooktest::k_DiamondType },
                .ShortType = "diamond",
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = nullptr,
            }).Succeeded()));

        types.Freeze();

        ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
        ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
        ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
        ASSERT_TRUE(kinds.Register<CombineKind>().has_value());
        kinds.Freeze();
    }

    template<typename T>
    [[nodiscard]] std::string EncodeData(const T& value) const
    {
        const vy::EncodeDataResult encoded =
            vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(), &value);
        EXPECT_TRUE(encoded.Succeeded());
        return encoded.DataJson;
    }

    [[nodiscard]] vy::AssetSnapshot MakeAssetSnapshot(const vy::AssetId& id,
                                                      std::string_view type,
                                                      std::string_view logical_path,
                                                      std::string_view name,
                                                      std::string data_json,
                                                      std::optional<vy::AssetId> prototype) const
    {
        vy::AssetSnapshot asset;
        asset.Document.Header.Type = std::string{ type };
        asset.Document.Header.SchemaVersion = 1;
        asset.Document.Header.Id = id;
        asset.Document.Header.Name = std::string{ name };
        asset.Document.Header.Prototype = prototype;
        asset.Document.DataJson = std::move(data_json);
        asset.LogicalPath = std::string{ logical_path };
        return asset;
    }

    vy::TypeRegistry types;
    cc::KindRegistry kinds;
};
} // namespace

TEST_F(SnapshotCookTest, RenameMoveLinkEditAndCloneKeepEveryRecipeKey)
{
    TempDir tempDir{ "verity_cook_stability" };
    const std::string toolProgram = WriteDummyToolFile(tempDir.Path() / "tool");
    const vy::BlobStore blobStore{ tempDir.Path() / "blobs" };
    const std::vector<std::byte> blobBytes = BytesOf("RAW-HEIGHT-DATA");
    const vy::BlobWriteResult blobWrite = blobStore.Write(blobBytes);
    ASSERT_TRUE(blobWrite.Succeeded());

    std::expected<std::unique_ptr<cc::ScratchFolder>, cc::Diagnostic> scratch =
        cc::ScratchFolder::Open(tempDir.Path() / "scratch");
    ASSERT_TRUE(scratch.has_value());

    cc::SourceTable sources;
    cc::ToolTable tools;
    cc::RecipeTable recipes;

    CompositeRuleData ruleData;
    ruleData.Tool = cc::ToolDescription
    {
        .Folder = tempDir.Path() / "tool",
        .Program = toolProgram,
        .OtherFiles = {},
    };

    vy::cook::CookRuleRegistry rules;
    rules.Register(snapshotcooktest::k_CompositeType, &CompositeCookRule, &ruleData);

    const vy::AssetId baseId = vy::GenerateAssetId();
    const vy::AssetId derivedId = vy::GenerateAssetId();
    const vy::AssetId previewId = vy::GenerateAssetId();
    const vy::AssetId compositeId = vy::GenerateAssetId();
    const vy::AssetId siblingId = vy::GenerateAssetId();

    const snapshotcooktest::Preset basePreset{ .Gain = 3, .Bias = 10 };
    const snapshotcooktest::Preview previewA{ .Mode = 1 };
    const snapshotcooktest::Composite compositeValue
    {
        .Scale = 4,
        .PresetRef = vy::Ref<snapshotcooktest::Preset>{ .Id = derivedId, .PathHint = "presets/derived", .Object = {} },
        .PreviewLink = vy::Link<snapshotcooktest::Preview>{ .Id = previewId, .PathHint = "preview/a" },
        .DataBlob = blobWrite.Ref,
    };
    const snapshotcooktest::Preset siblingPreset{ .Gain = 99, .Bias = 7 };

    const vy::AssetSnapshot baseSnap = MakeAssetSnapshot(
        baseId, snapshotcooktest::k_PresetType, "presets/base", "BasePreset", EncodeData(basePreset), std::nullopt);
    const vy::AssetSnapshot derivedSnap = MakeAssetSnapshot(
        derivedId, snapshotcooktest::k_PresetType, "presets/derived", "DerivedPreset",
        R"({"Bias":25})", baseId);
    const vy::AssetSnapshot previewSnap = MakeAssetSnapshot(
        previewId, snapshotcooktest::k_PreviewType, "preview/a", "PreviewA", EncodeData(previewA), std::nullopt);
    vy::AssetSnapshot compositeSnap = MakeAssetSnapshot(
        compositeId, snapshotcooktest::k_CompositeType, "composites/main", "CompositeMain",
        EncodeData(compositeValue), std::nullopt);
    compositeSnap.Document.Links.push_back(vy::AssetLinkEntry
                                           {
                                               .Key = "doc",
                                               .Id = previewId,
                                               .PathHint = "preview/a",
                                           });
    compositeSnap.Document.Header.Tags = { "initial", "alpha" };
    const vy::AssetSnapshot siblingSnap = MakeAssetSnapshot(
        siblingId, snapshotcooktest::k_PresetType, "presets/sibling", "SiblingPreset",
        EncodeData(siblingPreset), std::nullopt);

    auto lowerAndIngest = [&](const vy::Snapshot& snap,
                              const vy::AssetId& b_id,
                              const vy::AssetId& d_id,
                              const vy::AssetId& c_id,
                              const vy::AssetId& s_id)
    {
        const vy::cook::SnapshotCookContext ctx
        {
            .Snap = &snap,
            .Types = &types,
            .Blobs = &blobStore,
            .Sources = &sources,
            .Tools = &tools,
            .Rules = &rules,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };

        EXPECT_TRUE(builder.LowerAsset(b_id).Succeeded());
        EXPECT_TRUE(builder.LowerAsset(d_id).Succeeded());
        const vy::cook::LowerAssetResult compResult = builder.LowerAsset(c_id);
        EXPECT_TRUE(compResult.Succeeded());
        const vy::cook::LowerAssetResult sibResult = builder.LowerAsset(s_id);
        EXPECT_TRUE(sibResult.Succeeded());

        vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
        EXPECT_TRUE(ingested.Succeeded());

        struct RecipesOut
        {
            vy::cook::CookIngestResult Ingest;
            cc::RecipeId Base;
            cc::RecipeId Derived;
            cc::RecipeId Composite;
            cc::RecipeId Sibling;
        };

        const cc::RecipeId baseRecipe =
            builder.FindLowered(b_id) != nullptr
                ? ingested.Ingest.NodeRecipes[builder.FindLowered(b_id)->AssetNodeIndex]
                : cc::RecipeId{};
        const cc::RecipeId derivedRecipe =
            builder.FindLowered(d_id) != nullptr
                ? ingested.Ingest.NodeRecipes[builder.FindLowered(d_id)->AssetNodeIndex]
                : cc::RecipeId{};
        const cc::RecipeId compositeRecipe =
            compResult.Succeeded()
                ? ingested.Ingest.NodeRecipes[compResult.Output.NodeIndex]
                : cc::RecipeId{};
        const cc::RecipeId siblingRecipe =
            sibResult.Succeeded()
                ? ingested.Ingest.NodeRecipes[sibResult.Output.NodeIndex]
                : cc::RecipeId{};

        return RecipesOut
        {
            .Ingest = std::move(ingested),
            .Base = baseRecipe,
            .Derived = derivedRecipe,
            .Composite = compositeRecipe,
            .Sibling = siblingRecipe,
        };
    };

    auto makeSnapshot = [](const std::vector<const vy::AssetSnapshot*>& list)
    {
        vy::Snapshot snap;

        for (const vy::AssetSnapshot* item : list)
        {
            snap.Assets.emplace(item->Document.Header.Id, item);
        }

        return snap;
    };

    const vy::Snapshot initialSnap = makeSnapshot({ &baseSnap, &derivedSnap, &previewSnap, &compositeSnap, &siblingSnap });
    const auto initial = lowerAndIngest(initialSnap, baseId, derivedId, compositeId, siblingId);
    ASSERT_TRUE(initial.Ingest.Succeeded());

    EXPECT_EQ(RunRecipeBytes(initial.Composite, kinds, recipes, sources, tools, **scratch),
              "Gain=3;Bias=25;Scale=4;Blob=RAW-HEIGHT-DATA;Tool=1");

    // 1. Rename every asset.
    vy::AssetSnapshot baseRenamed = baseSnap;
    vy::AssetSnapshot derivedRenamed = derivedSnap;
    vy::AssetSnapshot previewRenamed = previewSnap;
    vy::AssetSnapshot compositeRenamed = compositeSnap;
    vy::AssetSnapshot siblingRenamed = siblingSnap;
    baseRenamed.Document.Header.Name = "BasePreset_Renamed";
    derivedRenamed.Document.Header.Name = "DerivedPreset_Renamed";
    previewRenamed.Document.Header.Name = "PreviewA_Renamed";
    compositeRenamed.Document.Header.Name = "CompositeMain_Renamed";
    siblingRenamed.Document.Header.Name = "SiblingPreset_Renamed";
    const vy::Snapshot renamedSnap =
        makeSnapshot({ &baseRenamed, &derivedRenamed, &previewRenamed, &compositeRenamed, &siblingRenamed });
    const auto renamed = lowerAndIngest(renamedSnap, baseId, derivedId, compositeId, siblingId);
    EXPECT_EQ(renamed.Ingest.Ingest.NodeRecipes, initial.Ingest.Ingest.NodeRecipes);

    // 2. Move logical paths.
    vy::AssetSnapshot baseMoved = baseRenamed;
    vy::AssetSnapshot derivedMoved = derivedRenamed;
    vy::AssetSnapshot previewMoved = previewRenamed;
    vy::AssetSnapshot compositeMoved = compositeRenamed;
    vy::AssetSnapshot siblingMoved = siblingRenamed;
    baseMoved.LogicalPath = "other/base_moved";
    derivedMoved.LogicalPath = "other/derived_moved";
    previewMoved.LogicalPath = "other/preview_moved";
    compositeMoved.LogicalPath = "other/composite_moved";
    siblingMoved.LogicalPath = "other/sibling_moved";
    const vy::Snapshot movedSnap =
        makeSnapshot({ &baseMoved, &derivedMoved, &previewMoved, &compositeMoved, &siblingMoved });
    const auto moved = lowerAndIngest(movedSnap, baseId, derivedId, compositeId, siblingId);
    EXPECT_EQ(moved.Ingest.Ingest.NodeRecipes, initial.Ingest.Ingest.NodeRecipes);

    // 3. Change Link<T>, top-level links, and tags.
    const vy::AssetId previewBId = vy::GenerateAssetId();
    const vy::AssetSnapshot previewBSnap = MakeAssetSnapshot(
        previewBId, snapshotcooktest::k_PreviewType, "preview/b", "PreviewB", EncodeData(snapshotcooktest::Preview{ .Mode = 9 }), std::nullopt);
    vy::AssetSnapshot compositeRelinked = compositeMoved;
    snapshotcooktest::Composite relinkedValue = compositeValue;
    relinkedValue.PreviewLink = vy::Link<snapshotcooktest::Preview>{ .Id = previewBId, .PathHint = "preview/b" };
    compositeRelinked.Document.DataJson = EncodeData(relinkedValue);
    compositeRelinked.Document.Links = { vy::AssetLinkEntry{ .Key = "other", .Id = previewBId, .PathHint = "preview/b" } };
    compositeRelinked.Document.Header.Tags = { "renamed", "beta", "gamma" };
    const vy::Snapshot relinkedSnap =
        makeSnapshot({ &baseMoved, &derivedMoved, &previewMoved, &previewBSnap, &compositeRelinked, &siblingMoved });
    const auto relinked = lowerAndIngest(relinkedSnap, baseId, derivedId, compositeId, siblingId);
    EXPECT_EQ(relinked.Ingest.Ingest.NodeRecipes, initial.Ingest.Ingest.NodeRecipes);

    // 4. Clone the entire chain with brand-new AssetIds.
    const vy::AssetId baseCloneId = vy::GenerateAssetId();
    const vy::AssetId derivedCloneId = vy::GenerateAssetId();
    const vy::AssetId compositeCloneId = vy::GenerateAssetId();
    const vy::AssetId siblingCloneId = vy::GenerateAssetId();

    vy::AssetSnapshot baseClone = baseMoved;
    baseClone.Document.Header.Id = baseCloneId;
    vy::AssetSnapshot derivedClone = derivedMoved;
    derivedClone.Document.Header.Id = derivedCloneId;
    derivedClone.Document.Header.Prototype = baseCloneId;
    vy::AssetSnapshot compositeClone = compositeRelinked;
    compositeClone.Document.Header.Id = compositeCloneId;
    snapshotcooktest::Composite clonedValue = relinkedValue;
    clonedValue.PresetRef.Id = derivedCloneId;
    compositeClone.Document.DataJson = EncodeData(clonedValue);
    vy::AssetSnapshot siblingClone = siblingMoved;
    siblingClone.Document.Header.Id = siblingCloneId;

    const vy::Snapshot clonedSnap =
        makeSnapshot({ &baseClone, &derivedClone, &previewBSnap, &compositeClone, &siblingClone });
    const auto cloned = lowerAndIngest(clonedSnap, baseCloneId, derivedCloneId, compositeCloneId, siblingCloneId);
    EXPECT_EQ(cloned.Ingest.Ingest.NodeRecipes, initial.Ingest.Ingest.NodeRecipes);

    // 5. Edit one field on BasePreset -> Base, Derived, and Composite change; Sibling stays identical.
    vy::AssetSnapshot baseEdited = baseSnap;
    baseEdited.Document.DataJson = EncodeData(snapshotcooktest::Preset{ .Gain = 8, .Bias = 10 });
    const vy::Snapshot editedSnap =
        makeSnapshot({ &baseEdited, &derivedSnap, &previewSnap, &compositeSnap, &siblingSnap });
    const auto edited = lowerAndIngest(editedSnap, baseId, derivedId, compositeId, siblingId);

    EXPECT_NE(edited.Base, initial.Base);
    EXPECT_NE(edited.Derived, initial.Derived);
    EXPECT_NE(edited.Composite, initial.Composite);
    EXPECT_EQ(edited.Sibling, initial.Sibling);
    EXPECT_EQ(RunRecipeBytes(edited.Composite, kinds, recipes, sources, tools, **scratch),
              "Gain=8;Bias=25;Scale=4;Blob=RAW-HEIGHT-DATA;Tool=1");
}

TEST_F(SnapshotCookTest, TwoAssetsFlatteningToIdenticalValuesShareOneRecipe)
{
    const vy::AssetId directId = vy::GenerateAssetId();
    const vy::AssetId protoId = vy::GenerateAssetId();
    const vy::AssetId childId = vy::GenerateAssetId();

    const vy::AssetSnapshot directSnap = MakeAssetSnapshot(
        directId,
        snapshotcooktest::k_PresetType,
        "presets/direct",
        "Direct",
        EncodeData(snapshotcooktest::Preset{ .Gain = 5, .Bias = 12 }),
        std::nullopt);
    const vy::AssetSnapshot protoSnap = MakeAssetSnapshot(
        protoId,
        snapshotcooktest::k_PresetType,
        "presets/proto",
        "Proto",
        EncodeData(snapshotcooktest::Preset{ .Gain = 5, .Bias = 99 }),
        std::nullopt);
    const vy::AssetSnapshot childSnap = MakeAssetSnapshot(
        childId,
        snapshotcooktest::k_PresetType,
        "presets/child",
        "Child",
        R"({"Bias":12})",
        protoId);

    vy::Snapshot snap;
    snap.Assets.emplace(directId, &directSnap);
    snap.Assets.emplace(protoId, &protoSnap);
    snap.Assets.emplace(childId, &childSnap);

    const vy::cook::SnapshotCookContext ctx{ .Snap = &snap, .Types = &types };
    vy::cook::SnapshotCookBuilder builder{ ctx };

    const vy::cook::LowerAssetResult directResult = builder.LowerAsset(directId);
    const vy::cook::LowerAssetResult childResult = builder.LowerAsset(childId);
    ASSERT_TRUE(directResult.Succeeded());
    ASSERT_TRUE(childResult.Succeeded());

    cc::RecipeTable recipes;
    const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
    ASSERT_TRUE(ingested.Succeeded());
    EXPECT_EQ(ingested.Ingest.NodeRecipes[directResult.Output.NodeIndex],
              ingested.Ingest.NodeRecipes[childResult.Output.NodeIndex]);
}

TEST_F(SnapshotCookTest, DiamondRefDeduplicatesSharedUpstreamNodeAndRefCycleIsRefused)
{
    const vy::AssetId aId = vy::GenerateAssetId();
    const vy::AssetId bId = vy::GenerateAssetId();
    const vy::AssetId cId = vy::GenerateAssetId();
    const vy::AssetId dId = vy::GenerateAssetId();

    const vy::AssetSnapshot aSnap = MakeAssetSnapshot(
        aId, snapshotcooktest::k_DiamondType, "d/a", "A",
        EncodeData(snapshotcooktest::DiamondNode{ .Weight = 1, .Deps = {} }), std::nullopt);
    const vy::AssetSnapshot bSnap = MakeAssetSnapshot(
        bId, snapshotcooktest::k_DiamondType, "d/b", "B",
        EncodeData(snapshotcooktest::DiamondNode{
            .Weight = 2,
            .Deps = { vy::Ref<snapshotcooktest::DiamondNode>{ .Id = aId } },
        }), std::nullopt);
    const vy::AssetSnapshot cSnap = MakeAssetSnapshot(
        cId, snapshotcooktest::k_DiamondType, "d/c", "C",
        EncodeData(snapshotcooktest::DiamondNode{
            .Weight = 3,
            .Deps = { vy::Ref<snapshotcooktest::DiamondNode>{ .Id = aId } },
        }), std::nullopt);
    const vy::AssetSnapshot dSnap = MakeAssetSnapshot(
        dId, snapshotcooktest::k_DiamondType, "d/d", "D",
        EncodeData(snapshotcooktest::DiamondNode{
            .Weight = 4,
            .Deps = {
                vy::Ref<snapshotcooktest::DiamondNode>{ .Id = bId },
                vy::Ref<snapshotcooktest::DiamondNode>{ .Id = cId },
            },
        }), std::nullopt);

    vy::Snapshot diamondSnap;
    diamondSnap.Assets.emplace(aId, &aSnap);
    diamondSnap.Assets.emplace(bId, &bSnap);
    diamondSnap.Assets.emplace(cId, &cSnap);
    diamondSnap.Assets.emplace(dId, &dSnap);

    const vy::cook::SnapshotCookContext diamondCtx{ .Snap = &diamondSnap, .Types = &types };
    vy::cook::SnapshotCookBuilder diamondBuilder{ diamondCtx };
    ASSERT_TRUE(diamondBuilder.LowerAsset(dId).Succeeded());

    EXPECT_EQ(diamondBuilder.Graph().Nodes.size(), 4u);
    const vy::cook::LoweredAsset* loweredA = diamondBuilder.FindLowered(aId);
    const vy::cook::LoweredAsset* loweredB = diamondBuilder.FindLowered(bId);
    const vy::cook::LoweredAsset* loweredC = diamondBuilder.FindLowered(cId);
    ASSERT_NE(loweredA, nullptr);
    ASSERT_NE(loweredB, nullptr);
    ASSERT_NE(loweredC, nullptr);
    ASSERT_EQ(loweredB->Refs.size(), 1u);
    ASSERT_EQ(loweredC->Refs.size(), 1u);
    EXPECT_EQ(loweredB->Refs[0].TargetOutput.NodeIndex, loweredA->AssetNodeIndex);
    EXPECT_EQ(loweredC->Refs[0].TargetOutput.NodeIndex, loweredA->AssetNodeIndex);

    cc::RecipeTable recipes;
    const vy::cook::CookIngestResult ingested = diamondBuilder.Ingest(kinds, recipes);
    ASSERT_TRUE(ingested.Succeeded());
    EXPECT_EQ(recipes.Count(), 4u);

    // Cycle X -> Y -> X must return VerityCode::RefCycle without hanging.
    const vy::AssetId xId = vy::GenerateAssetId();
    const vy::AssetId yId = vy::GenerateAssetId();
    const vy::AssetSnapshot xSnap = MakeAssetSnapshot(
        xId, snapshotcooktest::k_DiamondType, "c/x", "X",
        EncodeData(snapshotcooktest::DiamondNode{
            .Weight = 1,
            .Deps = { vy::Ref<snapshotcooktest::DiamondNode>{ .Id = yId } },
        }), std::nullopt);
    const vy::AssetSnapshot ySnap = MakeAssetSnapshot(
        yId, snapshotcooktest::k_DiamondType, "c/y", "Y",
        EncodeData(snapshotcooktest::DiamondNode{
            .Weight = 2,
            .Deps = { vy::Ref<snapshotcooktest::DiamondNode>{ .Id = xId } },
        }), std::nullopt);

    vy::Snapshot cycleSnap;
    cycleSnap.Assets.emplace(xId, &xSnap);
    cycleSnap.Assets.emplace(yId, &ySnap);

    const vy::cook::SnapshotCookContext cycleCtx{ .Snap = &cycleSnap, .Types = &types };
    vy::cook::SnapshotCookBuilder cycleBuilder{ cycleCtx };
    const vy::cook::LowerAssetResult cycleResult = cycleBuilder.LowerAsset(xId);
    EXPECT_EQ(cycleResult.Code, vy::VerityCode::RefCycle);
}

TEST_F(SnapshotCookTest, BlobRefErrorsWhenMissingOrSizeMismatched)
{
    TempDir tempDir{ "verity_cook_blob_err" };
    const vy::BlobStore blobStore{ tempDir.Path() / "blobs" };
    cc::SourceTable sources;

    const vy::BlobDigest missingDigest = vy::ComputeBlobDigest(BytesOf("DOES-NOT-EXIST"));
    const vy::BlobWriteResult existingBlob = blobStore.Write(BytesOf("HELLO"));
    ASSERT_TRUE(existingBlob.Succeeded());

    const vy::AssetId missingAssetId = vy::GenerateAssetId();
    const vy::AssetId mismatchAssetId = vy::GenerateAssetId();

    const vy::AssetSnapshot missingSnap = MakeAssetSnapshot(
        missingAssetId,
        snapshotcooktest::k_CompositeType,
        "c/missing",
        "MissingBlob",
        EncodeData(snapshotcooktest::Composite{
            .Scale = 1,
            .PresetRef = {},
            .PreviewLink = {},
            .DataBlob = vy::BlobRef{ .Digest = missingDigest, .SizeBytes = 14 },
        }),
        std::nullopt);

    const vy::AssetSnapshot mismatchSnap = MakeAssetSnapshot(
        mismatchAssetId,
        snapshotcooktest::k_CompositeType,
        "c/mismatch",
        "MismatchBlob",
        EncodeData(snapshotcooktest::Composite{
            .Scale = 1,
            .PresetRef = {},
            .PreviewLink = {},
            .DataBlob = vy::BlobRef{ .Digest = existingBlob.Ref.Digest, .SizeBytes = existingBlob.Ref.SizeBytes + 1 },
        }),
        std::nullopt);

    vy::Snapshot snap;
    snap.Assets.emplace(missingAssetId, &missingSnap);
    snap.Assets.emplace(mismatchAssetId, &mismatchSnap);

    const vy::cook::SnapshotCookContext ctx
    {
        .Snap = &snap,
        .Types = &types,
        .Blobs = &blobStore,
        .Sources = &sources,
    };

    vy::cook::SnapshotCookBuilder missingBuilder{ ctx };
    EXPECT_EQ(missingBuilder.LowerAsset(missingAssetId).Code, vy::VerityCode::BlobNotFound);

    vy::cook::SnapshotCookBuilder mismatchBuilder{ ctx };
    EXPECT_EQ(mismatchBuilder.LowerAsset(mismatchAssetId).Code, vy::VerityCode::BlobSizeMismatch);
}

TEST_F(SnapshotCookTest, PinnedSnapshotIsIsolatedFromConcurrentCommitterMutations)
{
    TempDir tempDir{ "verity_cook_isolation" };
    vy::VerityHost host;
    const vy::HostOptions options
    {
        .WriteDebounceMs = 50,
        .EnableFileWatcher = false,
        .EnableIndexWriter = false,
        .AllowReadOnlyFallback = false,
    };
    const vy::HostOpenResult opened = host.Open(tempDir.Path(), types, options);
    ASSERT_TRUE(opened.Succeeded());

    const vy::AssetId presetId = vy::GenerateAssetId();
    const vy::CommitResult created = host.GetCommitter().Submit(MakeProposal({
        MakeCreateOp(presetId,
                     snapshotcooktest::k_PresetType,
                     "presets/live",
                     "LivePreset",
                     EncodeData(snapshotcooktest::Preset{ .Gain = 11, .Bias = 2 }),
                     std::nullopt),
    }));
    ASSERT_TRUE(created.Succeeded());

    {
        // Pin snapshot 1 before committing an edit.
        const vy::SnapshotHandle snap1 = host.ReadSnapshot();
        ASSERT_TRUE(snap1.IsValid());

        const vy::CommitResult edited = host.GetCommitter().Submit(MakeProposal({
            vy::OpSetField
            {
                .Asset = presetId,
                .Object = {},
                .FieldPath = "Gain",
                .ValueJson = vy::MakeIntJson(42),
            },
        }));
        ASSERT_TRUE(edited.Succeeded());

        const vy::SnapshotHandle snap2 = host.ReadSnapshot();
        ASSERT_TRUE(snap2.IsValid());

        cc::RecipeTable recipes;
        const vy::cook::SnapshotCookContext ctx1{ .Snap = snap1.Get(), .Types = &types };
        vy::cook::SnapshotCookBuilder builder1{ ctx1 };
        const vy::cook::LowerAssetResult lowered1 = builder1.LowerAsset(presetId);
        ASSERT_TRUE(lowered1.Succeeded());
        const vy::cook::CookIngestResult ingested1 = builder1.Ingest(kinds, recipes);
        ASSERT_TRUE(ingested1.Succeeded());

        const vy::cook::SnapshotCookContext ctx2{ .Snap = snap2.Get(), .Types = &types };
        vy::cook::SnapshotCookBuilder builder2{ ctx2 };
        const vy::cook::LowerAssetResult lowered2 = builder2.LowerAsset(presetId);
        ASSERT_TRUE(lowered2.Succeeded());
        const vy::cook::CookIngestResult ingested2 = builder2.Ingest(kinds, recipes);
        ASSERT_TRUE(ingested2.Succeeded());

        EXPECT_NE(ingested1.Ingest.NodeRecipes[lowered1.Output.NodeIndex],
                  ingested2.Ingest.NodeRecipes[lowered2.Output.NodeIndex]);

        foundation::Scheduler scheduler;
        cc::Executor executor{ scheduler, kinds, recipes };
        {
            cc::Root root{ executor };
            root.Retarget(ingested1.Ingest.NodeRecipes[lowered1.Output.NodeIndex], cc::Transience::Transient);
            scheduler.Tick();
            const auto val1 = cc::DecodeAsset<snapshotcooktest::Preset>(executor.Artifacts().Get(root.View().Outputs[0]));
            ASSERT_TRUE(val1.has_value());
            EXPECT_EQ(val1->Gain, 11);

            root.Retarget(ingested2.Ingest.NodeRecipes[lowered2.Output.NodeIndex], cc::Transience::Transient);
            scheduler.Tick();
            const auto val2 = cc::DecodeAsset<snapshotcooktest::Preset>(executor.Artifacts().Get(root.View().Outputs[0]));
            ASSERT_TRUE(val2.has_value());
            EXPECT_EQ(val2->Gain, 42);
        }

        executor.Shutdown();
        scheduler.Tick();
    }

    host.Close();
}

TEST_F(SnapshotCookTest, MovingNestedNonCookFieldsKeepsRecipeId)
{
    vy::TypeRegistry localTypes;
    ASSERT_TRUE((localTypes.Register<snapshotcooktest::LayoutPreset,
                                     foundation::reflect::SchemaHash<snapshotcooktest::LayoutPreset>()>(
        vy::TypeRegistrationSpec
        {
            .Name = std::string{ snapshotcooktest::k_LayoutPresetType },
            .ShortType = "layout",
            .SchemaVersion = 1,
            .Storage = vy::StorageKind::Leaf,
            .Migrations = {},
            .Validator = nullptr,
        }).Succeeded()));
    localTypes.Freeze();

    const vy::AssetId id = vy::GenerateAssetId();
    const vy::AssetSnapshot beforeSnap = MakeAssetSnapshot(
        id,
        snapshotcooktest::k_LayoutPresetType,
        "layouts/a",
        "LayoutA",
        EncodeData(snapshotcooktest::LayoutPreset{
            .Scale = 2,
            .Primary = snapshotcooktest::LayoutNode{ .Gain = 5, .X = 1.0f, .Y = 2.0f },
            .Nodes = { snapshotcooktest::LayoutNode{ .Gain = 9, .X = 3.0f, .Y = 4.0f } },
        }),
        std::nullopt);
    const vy::AssetSnapshot afterSnap = MakeAssetSnapshot(
        id,
        snapshotcooktest::k_LayoutPresetType,
        "layouts/a",
        "LayoutA",
        EncodeData(snapshotcooktest::LayoutPreset{
            .Scale = 2,
            .Primary = snapshotcooktest::LayoutNode{ .Gain = 5, .X = 11.0f, .Y = 22.0f },
            .Nodes = { snapshotcooktest::LayoutNode{ .Gain = 9, .X = 13.0f, .Y = 24.0f } },
        }),
        std::nullopt);

    vy::Snapshot snap1;
    snap1.Assets.emplace(id, &beforeSnap);
    vy::Snapshot snap2;
    snap2.Assets.emplace(id, &afterSnap);

    cc::RecipeTable recipes;
    vy::cook::SnapshotCookBuilder builder1{ vy::cook::SnapshotCookContext{ .Snap = &snap1, .Types = &localTypes } };
    const vy::cook::LowerAssetResult lowered1 = builder1.LowerAsset(id);
    ASSERT_TRUE(lowered1.Succeeded());
    const vy::cook::CookIngestResult ingested1 = builder1.Ingest(kinds, recipes);
    ASSERT_TRUE(ingested1.Succeeded());

    vy::cook::SnapshotCookBuilder builder2{ vy::cook::SnapshotCookContext{ .Snap = &snap2, .Types = &localTypes } };
    const vy::cook::LowerAssetResult lowered2 = builder2.LowerAsset(id);
    ASSERT_TRUE(lowered2.Succeeded());
    const vy::cook::CookIngestResult ingested2 = builder2.Ingest(kinds, recipes);
    ASSERT_TRUE(ingested2.Succeeded());

    EXPECT_EQ(ingested1.Ingest.NodeRecipes[lowered1.Output.NodeIndex],
              ingested2.Ingest.NodeRecipes[lowered2.Output.NodeIndex]);
}

TEST_F(SnapshotCookTest, PreviewOverlayScrubUpdatesDownstreamRecipesWithoutMutatingSnapshot)
{
    TempDir tempDir{ "verity_cook_overlay" };
    const std::string toolProgram = WriteDummyToolFile(tempDir.Path() / "tool");
    const vy::BlobStore blobStore{ tempDir.Path() / "blobs" };
    const vy::BlobWriteResult blobWrite = blobStore.Write(BytesOf("RAW-HEIGHT-DATA"));
    ASSERT_TRUE(blobWrite.Succeeded());

    std::expected<std::unique_ptr<cc::ScratchFolder>, cc::Diagnostic> scratch =
        cc::ScratchFolder::Open(tempDir.Path() / "scratch");
    ASSERT_TRUE(scratch.has_value());

    cc::SourceTable sources;
    cc::ToolTable tools;
    cc::RecipeTable recipes;

    CompositeRuleData ruleData;
    ruleData.Tool = cc::ToolDescription
    {
        .Folder = tempDir.Path() / "tool",
        .Program = toolProgram,
        .OtherFiles = {},
    };

    vy::cook::CookRuleRegistry rules;
    rules.Register(snapshotcooktest::k_CompositeType, &CompositeCookRule, &ruleData);

    const vy::AssetId baseId = vy::GenerateAssetId();
    const vy::AssetId derivedId = vy::GenerateAssetId();
    const vy::AssetId compositeId = vy::GenerateAssetId();

    const std::string baseJson = EncodeData(snapshotcooktest::Preset{ .Gain = 3, .Bias = 10 });
    const vy::AssetSnapshot baseSnap = MakeAssetSnapshot(
        baseId, snapshotcooktest::k_PresetType, "presets/base", "BasePreset", baseJson, std::nullopt);
    const vy::AssetSnapshot derivedSnap = MakeAssetSnapshot(
        derivedId, snapshotcooktest::k_PresetType, "presets/derived", "DerivedPreset",
        R"({"Bias":25})", baseId);
    const vy::AssetSnapshot compositeSnap = MakeAssetSnapshot(
        compositeId,
        snapshotcooktest::k_CompositeType,
        "composites/main",
        "CompositeMain",
        EncodeData(snapshotcooktest::Composite{
            .Scale = 4,
            .PresetRef = vy::Ref<snapshotcooktest::Preset>{ .Id = derivedId },
            .PreviewLink = {},
            .DataBlob = blobWrite.Ref,
        }),
        std::nullopt);

    vy::Snapshot snap;
    snap.Assets.emplace(baseId, &baseSnap);
    snap.Assets.emplace(derivedId, &derivedSnap);
    snap.Assets.emplace(compositeId, &compositeSnap);

    auto runWithOverlay = [&](const vy::PreviewOverlay* overlay)
    {
        const vy::cook::SnapshotCookContext ctx
        {
            .Snap = &snap,
            .Types = &types,
            .Blobs = &blobStore,
            .Sources = &sources,
            .Tools = &tools,
            .Rules = &rules,
            .Overlay = overlay,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };

        EXPECT_TRUE(builder.LowerAsset(baseId).Succeeded());
        EXPECT_TRUE(builder.LowerAsset(derivedId).Succeeded());
        const vy::cook::LowerAssetResult compResult = builder.LowerAsset(compositeId);
        EXPECT_TRUE(compResult.Succeeded());

        const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
        EXPECT_TRUE(ingested.Succeeded());

        struct Out
        {
            cc::RecipeId Base;
            cc::RecipeId Derived;
            cc::RecipeId Composite;
        };

        return Out
        {
            .Base = ingested.Ingest.NodeRecipes[builder.FindLowered(baseId)->AssetNodeIndex],
            .Derived = ingested.Ingest.NodeRecipes[builder.FindLowered(derivedId)->AssetNodeIndex],
            .Composite = ingested.Ingest.NodeRecipes[compResult.Output.NodeIndex],
        };
    };

    const auto baseline = runWithOverlay(nullptr);
    EXPECT_EQ(RunRecipeBytes(baseline.Composite, kinds, recipes, sources, tools, **scratch),
              "Gain=3;Bias=25;Scale=4;Blob=RAW-HEIGHT-DATA;Tool=1");

    vy::PreviewOverlay overlay;
    overlay.SetDataJson(baseId, R"({"Gain":7})");
    const auto scrubbed = runWithOverlay(&overlay);

    EXPECT_NE(scrubbed.Base, baseline.Base);
    EXPECT_NE(scrubbed.Derived, baseline.Derived);
    EXPECT_NE(scrubbed.Composite, baseline.Composite);
    EXPECT_EQ(baseSnap.Document.DataJson, baseJson);
    EXPECT_EQ(RunRecipeBytes(scrubbed.Composite, kinds, recipes, sources, tools, **scratch),
              "Gain=7;Bias=25;Scale=4;Blob=RAW-HEIGHT-DATA;Tool=1");

    overlay.ClearAll();
    const auto restored = runWithOverlay(&overlay);
    EXPECT_EQ(restored.Base, baseline.Base);
    EXPECT_EQ(restored.Derived, baseline.Derived);
    EXPECT_EQ(restored.Composite, baseline.Composite);
}
