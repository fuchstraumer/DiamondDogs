#include <gtest/gtest.h>

#include "SeaState.hpp"
#include "SeaState.reflect.hpp"
#include "content/BytesSink.hpp"
#include "content/Encode.hpp"
#include "content/EncodeErased.hpp"
#include "reflect/TypeInfo.hpp"
#include "reflect/ValueAccess.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using foundation::reflect::FieldInfo;
    using foundation::reflect::GetTypeInfo;
    using foundation::reflect::PathResult;
    using foundation::reflect::ScalarValue;
    using foundation::reflect::SetValue;
    using foundation::reflect::TypeInfo;
    using foundation::reflect::ValueResult;
    using ocean::SeaState;

    using MemberPair = std::pair<std::string_view, float SeaState::*>;

    // a list that is independent of the descriptor, so that a name paired with the wrong member fails here
    const std::array<MemberPair, 15> k_ExpectedMembers
    {
        MemberPair{ "WindForce", &SeaState::WindForce },
        MemberPair{ "Openness", &SeaState::Openness },
        MemberPair{ "WindDirection", &SeaState::WindDirection },
        MemberPair{ "Spread", &SeaState::Spread },
        MemberPair{ "Regularity", &SeaState::Regularity },
        MemberPair{ "RippleDetail", &SeaState::RippleDetail },
        MemberPair{ "Depth", &SeaState::Depth },
        MemberPair{ "SwellHeight", &SeaState::SwellHeight },
        MemberPair{ "SwellPeriod", &SeaState::SwellPeriod },
        MemberPair{ "SwellDirection", &SeaState::SwellDirection },
        MemberPair{ "SwellOrder", &SeaState::SwellOrder },
        MemberPair{ "HeightScale", &SeaState::HeightScale },
        MemberPair{ "WhitecapThreshold", &SeaState::WhitecapThreshold },
        MemberPair{ "FoamAmount", &SeaState::FoamAmount },
        MemberPair{ "CrestSharpness", &SeaState::CrestSharpness },
    };

    const TypeInfo& SeaInfo()
    {
        return GetTypeInfo<SeaState>();
    }

    std::vector<std::byte> EncodedBytes(const SeaState& state)
    {
        foundation::content::BytesSink sink;
        foundation::content::Encode(state, sink);

        return sink.TakeBytes();
    }

    void ExpectEveryFieldInsideItsLimits(const SeaState& state, std::string_view label)
    {
        for (const FieldInfo& field : SeaInfo().Fields)
        {
            const float value = *static_cast<const float*>(foundation::reflect::FieldAddress(field, &state));

            SeaState copy = state;
            const PathResult written =
                SetValue(SeaInfo(), &copy, field.Name, ScalarValue{ static_cast<double>(value) });

            EXPECT_TRUE(written.Succeeded()) << label << " " << field.Name << " = " << value;
        }
    }
}

TEST(SeaStateDescriptorTest, FieldsPairEachNameWithItsMemberInDeclarationOrder)
{
    const std::span<const FieldInfo> fields = SeaInfo().Fields;

    ASSERT_EQ(fields.size(), k_ExpectedMembers.size());

    const SeaState state{};

    for (size_t index = 0; index < fields.size(); ++index)
    {
        const auto& [name, member] = k_ExpectedMembers[index];

        EXPECT_EQ(fields[index].Name, name);
        EXPECT_EQ(foundation::reflect::FieldAddress(fields[index], &state), &(state.*member)) << name;
    }
}

TEST(SeaStateDescriptorTest, EveryFieldHasADoc)
{
    EXPECT_FALSE(SeaInfo().Doc.empty());

    for (const FieldInfo& field : SeaInfo().Fields)
    {
        EXPECT_FALSE(field.Metadata.Doc.empty()) << field.Name;
    }
}

TEST(SeaStateDescriptorTest, DefaultsAndPresetsAreInsideTheLimits)
{
    ExpectEveryFieldInsideItsLimits(SeaState{}, "default");

    for (const ocean::SeaStatePreset& preset : ocean::SeaStatePresets())
    {
        ExpectEveryFieldInsideItsLimits(preset.State, preset.Name);
    }
}

TEST(SeaStateDescriptorTest, TableWalkMatchesEncode)
{
    SeaState state{};

    foundation::content::BytesSink erasedSink;
    foundation::content::EncodeErased(SeaInfo(), &state, erasedSink);

    EXPECT_EQ(EncodedBytes(state), erasedSink.TakeBytes());

    for (const ocean::SeaStatePreset& preset : ocean::SeaStatePresets())
    {
        foundation::content::BytesSink presetSink;
        foundation::content::EncodeErased(SeaInfo(), &preset.State, presetSink);

        EXPECT_EQ(EncodedBytes(preset.State), presetSink.TakeBytes()) << preset.Name;
    }
}

TEST(SeaStateDescriptorTest, EachWriteReachesOnlyItsMember)
{
    for (const auto& [name, member] : k_ExpectedMembers)
    {
        const SeaState before{};
        SeaState after = before;

        // every limit in the descriptor contains 0.75, except the minimum of SwellPeriod
        const double value = name == "SwellPeriod" ? 3.25 : 0.75;

        ASSERT_TRUE(SetValue(SeaInfo(), &after, name, ScalarValue{ value }).Succeeded()) << name;
        EXPECT_EQ(after.*member, static_cast<float>(value)) << name;

        for (const auto& [otherName, otherMember] : k_ExpectedMembers)
        {
            if (otherName != name)
            {
                EXPECT_EQ(after.*otherMember, before.*otherMember) << name << " changed " << otherName;
            }
        }
    }
}

TEST(SeaStateDescriptorTest, WritesOutsideTheLimitsLeaveTheStateUnchanged)
{
    SeaState state{};

    const std::vector<std::byte> before = EncodedBytes(state);

    const std::array<std::pair<std::string_view, double>, 8> refusals
    {
        std::pair<std::string_view, double>{ "WindForce", 12.5 },
        std::pair<std::string_view, double>{ "WindForce", -1.0 },
        std::pair<std::string_view, double>{ "Openness", 1.5 },
        std::pair<std::string_view, double>{ "Regularity", 3.5 },
        std::pair<std::string_view, double>{ "Depth", 0.0 },
        std::pair<std::string_view, double>{ "SwellHeight", -0.5 },
        std::pair<std::string_view, double>{ "SwellPeriod", 1.0 },
        std::pair<std::string_view, double>{ "FoamAmount", -0.1 },
    };

    for (const auto& [name, value] : refusals)
    {
        const PathResult written = SetValue(SeaInfo(), &state, name, ScalarValue{ value });

        ASSERT_FALSE(written.Succeeded()) << name;
        EXPECT_EQ(written.Code, ValueResult::OutOfRange) << name;
    }

    EXPECT_EQ(EncodedBytes(state), before);
}

