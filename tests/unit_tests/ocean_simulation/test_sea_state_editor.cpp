#include <gtest/gtest.h>

#include "EditProposal.hpp"
#include "Remap.hpp"
#include "SeaState.hpp"
#include "SeaStateEditor.hpp"

#include <array>
#include <cmath>
#include <numbers>
#include <span>

namespace
{
    const dd::ui::Remap& FindRemap(const dd::ui::RemapRegistry& remaps, std::string_view name)
    {
        const dd::ui::Remap* remap = remaps.Find(name);
        EXPECT_NE(remap, nullptr);
        return *remap;
    }
}

TEST(SeaStateEditorTests, WaveOrderHitsTheDefaultsAndRoundTrips)
{
    dd::ui::RemapRegistry remaps;
    ocean_loom::RegisterSeaStateRemaps(remaps);
    ASSERT_EQ(remaps.Count(), 2);
    const dd::ui::Remap& waveOrder = FindRemap(remaps, ocean_loom::k_WaveOrderRemap);

    // the default sea reads as the middle of the control
    const ocean::SeaState defaults{};
    EXPECT_NEAR(waveOrder.Read(&defaults), 0.5, 1.0e-6);

    for (const double order : { 0.0, 0.25, 0.5, 0.8, 1.0 })
    {
        ocean::SeaState state{};
        dd::ui::ProposalBuffer proposals;
        EXPECT_EQ(dd::ui::ProposeRemap(waveOrder, order, &state, "", 7u, dd::ui::CommitKind::Commit, proposals), 3);
        ASSERT_TRUE(ocean_loom::ApplySeaStateProposals(proposals.Proposals(), state));
        EXPECT_NEAR(waveOrder.Read(&state), order, 1.0e-6) << order;
    }

    // the ends of the control: a loose sea and an ordered one
    ocean::SeaState state{};
    dd::ui::ProposalBuffer proposals;
    (void)dd::ui::ProposeRemap(waveOrder, 1.0, &state, "", 7u, dd::ui::CommitKind::Commit, proposals);
    ASSERT_TRUE(ocean_loom::ApplySeaStateProposals(proposals.Proposals(), state));
    EXPECT_FLOAT_EQ(state.Spread, 0.0f);
    EXPECT_FLOAT_EQ(state.Regularity, 0.8f);
    EXPECT_FLOAT_EQ(state.SwellOrder, 1.0f);
    // the remap touches only its three fields
    EXPECT_FLOAT_EQ(state.WindForce, defaults.WindForce);
    EXPECT_FLOAT_EQ(state.SwellPeriod, defaults.SwellPeriod);
}

TEST(SeaStateEditorTests, SwellLengthWritesThePeriod)
{
    dd::ui::RemapRegistry remaps;
    ocean_loom::RegisterSeaStateRemaps(remaps);
    const dd::ui::Remap& swellLength = FindRemap(remaps, ocean_loom::k_SwellLengthRemap);

    // deep water: L = g T^2 / 2 pi, so the default 11 s swell is about 189 m long
    const ocean::SeaState defaults{};
    EXPECT_NEAR(swellLength.Read(&defaults), 9.81 * 121.0 / (2.0 * std::numbers::pi), 1.0e-3);

    ocean::SeaState state{};
    dd::ui::ProposalBuffer proposals;
    EXPECT_EQ(dd::ui::ProposeRemap(swellLength, 400.0, &state, "", 7u, dd::ui::CommitKind::Preview, proposals), 1);
    ASSERT_EQ(proposals.Proposals().size(), 1u);
    EXPECT_EQ(proposals.Proposals()[0].Path, "SwellPeriod");
    ASSERT_TRUE(ocean_loom::ApplySeaStateProposals(proposals.Proposals(), state));
    EXPECT_NEAR(static_cast<double>(state.SwellPeriod), std::sqrt(2.0 * std::numbers::pi * 400.0 / 9.81), 1.0e-4);
    EXPECT_NEAR(swellLength.Read(&state), 400.0, 1.0e-2);
}

TEST(SeaStateEditorTests, AnInspectorEditRaisesTheSeaStateChange)
{
    // the panel sets PanelChanges::SeaState from this return value
    ocean::SeaState state{};
    EXPECT_FALSE(ocean_loom::ApplySeaStateProposals({}, state));

    const std::array<dd::ui::EditProposal, 1> edit
    {
        dd::ui::EditProposal{ .TargetId = 1u, .Path = "WindForce", .Commit = dd::ui::CommitKind::Preview, .Value = 7.5 },
    };
    EXPECT_TRUE(ocean_loom::ApplySeaStateProposals(edit, state));
    EXPECT_FLOAT_EQ(state.WindForce, 7.5f);

    // a path the sea state does not have changes nothing and raises nothing
    const std::array<dd::ui::EditProposal, 1> wrong
    {
        dd::ui::EditProposal{ .TargetId = 1u, .Path = "NoSuchField", .Commit = dd::ui::CommitKind::Commit, .Value = 1.0 },
    };
    EXPECT_FALSE(ocean_loom::ApplySeaStateProposals(wrong, state));
}

TEST(SeaStateEditorTests, TheDecoratorWarnsOnANonPhysicalHeightScale)
{
    ocean::SeaState state{};
    const ocean::SeaStateResult resolved = ocean::ApplySeaState(state, ocean::SpectrumParameters{});
    const ocean_loom::SeaStateDecorationData data{ &state, &resolved.Readout, &resolved.Spectrum };

    EXPECT_FALSE(ocean_loom::DecorateSeaState("HeightScale", &data).has_value());

    state.HeightScale = 1.5f;
    const std::optional<dd::ui::FieldDecoration> warning = ocean_loom::DecorateSeaState("HeightScale", &data);
    ASSERT_TRUE(warning.has_value());
    EXPECT_TRUE(warning->HintIsWarning);
    EXPECT_FALSE(warning->HintText.empty());
}
