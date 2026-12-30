#include "verity/AssetMerge.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <string>

namespace
{
using Json = nlohmann::json;

std::string Asset(const std::string& tags, const std::string& objects)
{
    return R"({"vy":1,"type":"Graph","schema":1,"id":"a1","name":"n","tags":)" + tags + R"(,"data":{"objects":)"
           + objects + "}}";
}

const std::string kObjects = R"({"1":{"params":{"Octaves":3,"Scale":1}},"2":{"params":{"Octaves":4}}})";

Json ParseMerged(const vy::MergeResult& result)
{
    return Json::parse(result.MergedJson, nullptr, false);
}
} // namespace

TEST(AssetMerge, DisjointObjectEditsMergeCleanly)
{
    const std::string base = Asset("[]", kObjects);
    const std::string ours = Asset("[]", R"({"1":{"params":{"Octaves":5,"Scale":1}},"2":{"params":{"Octaves":4}}})");
    const std::string theirs = Asset("[]", R"({"1":{"params":{"Octaves":3,"Scale":1}},"2":{"params":{"Octaves":9}}})");
    const vy::MergeResult result = vy::MergeAssetJson(base, ours, theirs);
    ASSERT_EQ(result.Status, vy::MergeStatus::Clean);
    const Json merged = ParseMerged(result);
    ASSERT_FALSE(merged.is_discarded());
    EXPECT_EQ(merged["data"]["objects"]["1"]["params"]["Octaves"], 5);
    EXPECT_EQ(merged["data"]["objects"]["2"]["params"]["Octaves"], 9);
}

TEST(AssetMerge, AddNodeAndEditOtherNodeMergeCleanly)
{
    const std::string base = Asset("[]", kObjects);
    const std::string ours = Asset("[]", R"({"1":{"params":{"Octaves":3,"Scale":1}},"2":{"params":{"Octaves":4}},"3":{"x":1}})");
    const std::string theirs = Asset("[]", R"({"1":{"params":{"Octaves":7,"Scale":1}},"2":{"params":{"Octaves":4}}})");
    const vy::MergeResult result = vy::MergeAssetJson(base, ours, theirs);
    ASSERT_EQ(result.Status, vy::MergeStatus::Clean);
    const Json merged = ParseMerged(result);
    ASSERT_FALSE(merged.is_discarded());
    EXPECT_TRUE(merged["data"]["objects"].contains("3"));
    EXPECT_EQ(merged["data"]["objects"]["1"]["params"]["Octaves"], 7);
}

TEST(AssetMerge, ConvergentEditsAreClean)
{
    const std::string base = Asset("[]", kObjects);
    const std::string edited = Asset("[]", R"({"1":{"params":{"Octaves":8,"Scale":1}},"2":{"params":{"Octaves":4}}})");
    const vy::MergeResult result = vy::MergeAssetJson(base, edited, edited);
    ASSERT_EQ(result.Status, vy::MergeStatus::Clean);
    EXPECT_TRUE(result.Conflicts.empty());
}

TEST(AssetMerge, ConflictingEditReportsExactPathAndKeepsOurs)
{
    const std::string base = Asset("[]", kObjects);
    const std::string ours = Asset("[]", R"({"1":{"params":{"Octaves":3,"Scale":1}},"2":{"params":{"Octaves":5}}})");
    const std::string theirs = Asset("[]", R"({"1":{"params":{"Octaves":3,"Scale":1}},"2":{"params":{"Octaves":6}}})");
    const vy::MergeResult result = vy::MergeAssetJson(base, ours, theirs);
    ASSERT_EQ(result.Status, vy::MergeStatus::Conflict);
    ASSERT_EQ(result.Conflicts.size(), 1U);
    EXPECT_EQ(result.Conflicts[0].FieldPath, "data.objects.2.params.Octaves");
    EXPECT_EQ(result.Conflicts[0].BaseJson, "4");
    EXPECT_EQ(result.Conflicts[0].OursJson, "5");
    EXPECT_EQ(result.Conflicts[0].TheirsJson, "6");
    const Json merged = ParseMerged(result);
    ASSERT_FALSE(merged.is_discarded());
    EXPECT_EQ(merged["data"]["objects"]["2"]["params"]["Octaves"], 5);
}

TEST(AssetMerge, DeleteVersusModifyConflicts)
{
    const std::string base = Asset("[]", kObjects);
    const std::string ours = Asset("[]", R"({"1":{"params":{"Octaves":3,"Scale":1}}})");
    const std::string theirs = Asset("[]", R"({"1":{"params":{"Octaves":3,"Scale":1}},"2":{"params":{"Octaves":9}}})");
    const vy::MergeResult result = vy::MergeAssetJson(base, ours, theirs);
    ASSERT_EQ(result.Status, vy::MergeStatus::Conflict);
    ASSERT_EQ(result.Conflicts.size(), 1U);
    EXPECT_EQ(result.Conflicts[0].FieldPath, "data.objects.2");
    EXPECT_TRUE(result.Conflicts[0].OursJson.empty());
    EXPECT_FALSE(result.Conflicts[0].TheirsJson.empty());
    const Json merged = ParseMerged(result);
    ASSERT_FALSE(merged.is_discarded());
    EXPECT_FALSE(merged["data"]["objects"].contains("2"));
}

TEST(AssetMerge, DisjointTagAdditionsMergeCleanly)
{
    const std::string base = Asset(R"(["a"])", kObjects);
    const std::string ours = Asset(R"(["a","c"])", kObjects);
    const std::string theirs = Asset(R"(["a","b"])", kObjects);
    const vy::MergeResult result = vy::MergeAssetJson(base, ours, theirs);
    ASSERT_EQ(result.Status, vy::MergeStatus::Clean);
    const Json merged = ParseMerged(result);
    ASSERT_FALSE(merged.is_discarded());
    const Json expected = Json::parse(R"(["a","b","c"])");
    EXPECT_EQ(merged["tags"], expected);
}

TEST(AssetMerge, MalformedInputIsError)
{
    const std::string good = Asset("[]", kObjects);
    const vy::MergeResult result = vy::MergeAssetJson(good, "{not json", good);
    EXPECT_EQ(result.Status, vy::MergeStatus::Error);
    ASSERT_EQ(result.Diagnostics.size(), 1U);
    EXPECT_EQ(result.Diagnostics[0].Code, vy::VerityCode::ParseError);
}

TEST(AssetMerge, IdOrTypeMismatchIsError)
{
    const std::string base = Asset("[]", kObjects);
    std::string other_id = base;
    other_id.replace(other_id.find("a1"), 2, "b2");
    const vy::MergeResult id_result = vy::MergeAssetJson(base, other_id, base);
    EXPECT_EQ(id_result.Status, vy::MergeStatus::Error);
    ASSERT_EQ(id_result.Diagnostics.size(), 1U);
    EXPECT_EQ(id_result.Diagnostics[0].Code, vy::VerityCode::MergeIncompatible);

    std::string other_type = base;
    other_type.replace(other_type.find("Graph"), 5, "Other");
    const vy::MergeResult type_result = vy::MergeAssetJson(base, base, other_type);
    EXPECT_EQ(type_result.Status, vy::MergeStatus::Error);
    ASSERT_EQ(type_result.Diagnostics.size(), 1U);
    EXPECT_EQ(type_result.Diagnostics[0].Code, vy::VerityCode::MergeIncompatible);
}

TEST(AssetMerge, DisjointKeysInNewlyIntroducedObjectMergeCleanly)
{
    const std::string base = Asset("[]", kObjects);
    const std::string ours =
        R"({"vy":1,"type":"Graph","schema":1,"id":"a1","name":"n","tags":[],"data":{"objects":)" + kObjects
        + R"(},"links":{"a":{"id":"11111111-1111-4111-8111-111111111111"}}})";
    const std::string theirs =
        R"({"vy":1,"type":"Graph","schema":1,"id":"a1","name":"n","tags":[],"data":{"objects":)" + kObjects
        + R"(},"links":{"b":{"id":"22222222-2222-4222-8222-222222222222"}}})";
    const vy::MergeResult result = vy::MergeAssetJson(base, ours, theirs);
    ASSERT_EQ(result.Status, vy::MergeStatus::Clean);
    EXPECT_TRUE(result.Conflicts.empty());
    const Json merged = ParseMerged(result);
    ASSERT_FALSE(merged.is_discarded());
    EXPECT_TRUE(merged["links"].contains("a"));
    EXPECT_TRUE(merged["links"].contains("b"));
}
