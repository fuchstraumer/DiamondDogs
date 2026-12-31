#include "AssetKind.hpp"
#include "Executor.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "PlanetDescriptor.hpp"
#include "PlanetDescriptor.reflect.hpp"
#include "RecipeTable.hpp"
#include "SeaState.reflect.hpp"
#include "SeaStateData.hpp"
#include "async/Scheduler.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityIds.hpp"
#include <gtest/gtest.h>
#include <expected>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

// The data of real Verity assets through cc.Asset: Verity writes the JSON, and cc reads it with another reader.

namespace assetincctest
{
struct Round
{
    float Radius{ 1.0f };
};

struct Shaped
{
    std::variant<Round> Shape;
};
} // namespace assetincctest

template<>
struct foundation::reflect::Describe<assetincctest::Round>
{
    using T = assetincctest::Round;

    static constexpr std::string_view Name = "assetincctest.Round";
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Radius", &T::Radius },
    };
};

template<>
struct foundation::reflect::Describe<assetincctest::Shaped>
{
    using T = assetincctest::Shaped;

    static constexpr std::string_view Name = "assetincctest.Shaped";
    static constexpr std::tuple Fields
    {
        Field<T, std::variant<assetincctest::Round>>{ "Shape", &T::Shape },
    };
};

namespace
{
class AssetInCcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
        kinds.Freeze();
        ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
        types.Freeze();
    }

    // Writes the value as an asset file with a new ID and this name, and reads the file back.
    template<typename T>
    vy::AssetDocument MakeDocument(std::string_view type, std::string_view name, const T& value) const
    {
        vy::AssetHeader header;
        header.Type = std::string{ type };
        header.SchemaVersion = 1;
        header.Id = vy::GenerateAssetId();
        header.Name = std::string{ name };
        const vy::AssetWriteResult file = vy::WriteTypedAsset(header, value, {});
        EXPECT_TRUE(file.Succeeded());
        vy::AssetReadResult read = vy::ReadAssetDocument(file.JsonText, types);
        EXPECT_TRUE(read.Succeeded());

        return std::move(read.Document);
    }

    // Runs one cc.Asset node, and decodes its output.
    template<typename T>
    std::expected<T, std::vector<cc::Diagnostic>> RunAndDecode(const vy::AssetDocument& document)
    {
        cc::RecipeTable recipes;
        const auto ingest = cc::Ingest(GraphOf(document), kinds, recipes);
        foundation::Scheduler scheduler;
        cc::Executor executor{ scheduler, kinds, recipes };
        std::expected<T, std::vector<cc::Diagnostic>> value{ std::unexpect };

        if (ingest.has_value())
        {
            cc::Root root{ executor };
            root.Retarget(ingest->NodeRecipes[0], cc::Transience::Transient);
            scheduler.Tick();
            const cc::RootView view = root.View();

            if (!view.Outputs.empty())
            {
                value = cc::DecodeAsset<T>(executor.Artifacts().Get(view.Outputs[0]));
            }
        }

        scheduler.Tick();

        return value;
    }

    static cc::AuthoredGraph GraphOf(const vy::AssetDocument& document)
    {
        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeAssetNode(document.Header.Type, document.DataJson));

        return graph;
    }

    cc::KindRegistry kinds;
    vy::TypeRegistry types;
};
} // namespace

TEST_F(AssetInCcTest, ARenamedCopyHasTheSameRecipeAndAnEditHasAnother)
{
    ocean::SeaState sea{};
    sea.WindForce = 7.5f;
    const vy::AssetDocument first = MakeDocument(vy::k_SeaStateTypeName, "Storm", sea);
    const vy::AssetDocument copy = MakeDocument(vy::k_SeaStateTypeName, "Storm, renamed", sea);
    sea.WindForce = 7.25f;
    const vy::AssetDocument edited = MakeDocument(vy::k_SeaStateTypeName, "Storm", sea);
    ASSERT_NE(first.Header.Id, copy.Header.Id);

    cc::RecipeTable recipes;
    const auto firstRecipes = cc::Ingest(GraphOf(first), kinds, recipes);
    const auto copyRecipes = cc::Ingest(GraphOf(copy), kinds, recipes);
    const auto editedRecipes = cc::Ingest(GraphOf(edited), kinds, recipes);
    ASSERT_TRUE(firstRecipes.has_value() && copyRecipes.has_value() && editedRecipes.has_value());

    EXPECT_EQ(firstRecipes->NodeRecipes, copyRecipes->NodeRecipes);
    EXPECT_NE(firstRecipes->NodeRecipes, editedRecipes->NodeRecipes);
}

TEST_F(AssetInCcTest, EveryValueOfABuiltInAssetArrives)
{
    ocean::SeaState sea{};
    sea.WindForce = 7.1f;
    sea.SwellHeight = 2.2f;
    const vy::AssetDocument seaDocument = MakeDocument(vy::k_SeaStateTypeName, "Storm", sea);
    const auto readSea = RunAndDecode<ocean::SeaState>(seaDocument);
    ASSERT_TRUE(readSea.has_value());
    EXPECT_EQ(readSea->WindForce, 7.1f);
    // written again by Verity, so this compares every field
    EXPECT_EQ(MakeDocument(vy::k_SeaStateTypeName, "Storm", *readSea).DataJson, seaDocument.DataJson);

    const vy::AssetDocument planetDocument =
        MakeDocument(vy::k_PlanetDescriptorTypeName, "Planet", planet::PlanetDescriptor{});
    const auto readPlanet = RunAndDecode<planet::PlanetDescriptor>(planetDocument);
    ASSERT_TRUE(readPlanet.has_value()) << (readPlanet.error().empty() ? "" : readPlanet.error()[0].Message);
    EXPECT_EQ(MakeDocument(vy::k_PlanetDescriptorTypeName, "Planet", *readPlanet).DataJson, planetDocument.DataJson);
}

TEST_F(AssetInCcTest, AVariantDecodesCleanlyThroughCcAsset)
{
    const assetincctest::Shaped shaped{ .Shape = assetincctest::Round{ .Radius = 5.0f } };
    const vy::EncodeDataResult data =
        vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<assetincctest::Shaped>(), &shaped);
    ASSERT_TRUE(data.Succeeded());

    vy::AssetDocument document;
    document.Header.Type = "assetincctest.Shaped";
    document.DataJson = data.DataJson;

    const std::expected<assetincctest::Shaped, std::vector<cc::Diagnostic>> decoded =
        RunAndDecode<assetincctest::Shaped>(document);
    ASSERT_TRUE(decoded.has_value()) << (decoded.error().empty() ? data.DataJson : decoded.error()[0].Message);
    ASSERT_TRUE(std::holds_alternative<assetincctest::Round>(decoded->Shape));
    EXPECT_EQ(std::get<assetincctest::Round>(decoded->Shape).Radius, 5.0f);
}
