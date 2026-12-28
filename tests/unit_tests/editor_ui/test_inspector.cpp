#include "EditProposal.hpp"
#include "ImGuiModule.hpp"
#include "Inspector.hpp"
#include "Remap.hpp"
#include "UiTheme.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace
{
    class HeadlessImGuiFrame
    {
    public:
        HeadlessImGuiFrame() :
            context{ ImGui::CreateContext() }
        {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2{ 1280.0f, 720.0f };
            io.DeltaTime = 1.0f / 60.0f;
            io.IniFilename = nullptr;
            // headless: no renderer uploads the atlas, so declare one that takes textures (1.92 protocol)
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            ImGui::NewFrame();
        }

        ~HeadlessImGuiFrame()
        {
            if (ended)
            {
                ImGui::DestroyContext(context);
                return;
            }

            if (begunWindow)
            {
                ImGui::End();
            }

            ImGui::Render();
            ImGui::EndFrame();
            ImGui::DestroyContext(context);
        }

        HeadlessImGuiFrame(const HeadlessImGuiFrame&) = delete;
        HeadlessImGuiFrame& operator=(const HeadlessImGuiFrame&) = delete;

        void BeginWindow(const char* name, float width, float height)
        {
            ImGui::SetNextWindowPos(ImVec2{ 20.0f, 30.0f }, ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2{ width, height }, ImGuiCond_Always);
            begunWindow = ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoDecoration);
            EXPECT_TRUE(begunWindow);
        }

        void EndFrameAndRender()
        {
            if (begunWindow)
            {
                ImGui::End();
                begunWindow = false;
            }

            ImGui::Render();
            ImGui::EndFrame();
            ended = true;
        }

    private:
        ImGuiContext* context{ nullptr };
        bool begunWindow{ false };
        bool ended{ false };
    };

    enum class SmallMode : uint8_t
    {
        Invalid = 0,
        Calm,
        Chop,
        Storm,
    };

    enum class LargeMode : uint8_t
    {
        Invalid = 0,
        PresetA,
        PresetB,
        PresetC,
        PresetD,
        PresetE,
    };

    struct NestedParams
    {
        int32_t Value{ 10 };
        float Ratio{ 0.5f };
    };

    struct VariantAltA
    {
        float Alpha{ 1.0f };
    };

    struct VariantAltB
    {
        std::string Tag{ "alt_b" };
    };

    struct TypeTaggedStruct
    {
        int32_t Score{ 42 };
    };

    struct CustomDelegatedStruct
    {
        int32_t First{ 1 };
        bool Second{ false };
    };

    struct InspectorScene
    {
        bool Enabled{ true };
        int32_t Count{ 5 };
        uint64_t Seed{ 99u };
        float Speed{ 12.5f };
        double Gain{ 2.25 };
        std::string Name{ "ocean" };
        SmallMode Mode{ SmallMode::Chop };
        LargeMode Palette{ LargeMode::PresetC };
        float AngleDeg{ 30.0f };
        float BlendPercent{ 0.75f };
        std::array<float, 3> Albedo{ 0.2f, 0.4f, 0.6f };
        std::array<float, 4> Tint{ 0.1f, 0.2f, 0.3f, 1.0f };
        std::array<int32_t, 6> LargeFixed{ 1, 2, 3, 4, 5, 6 };
        std::vector<int32_t> Items{ 10, 20 };
        NestedParams Nested{};
        std::optional<NestedParams> MaybeNested{};
        std::variant<VariantAltA, VariantAltB> Choice{ VariantAltA{} };
        TypeTaggedStruct TaggedStruct{};
        int32_t ReadOnlyValue{ 77 };
        int32_t HiddenValue{ 888 };
    };

    struct DecoratorCapture
    {
        mutable std::vector<std::string> VisitedPaths;
    };

    [[nodiscard]] std::optional<dd::ui::FieldDecoration> CaptureDecoratorCallback(
        std::string_view field_path,
        const void* user_data);
    void DummyDrawerA(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value);
    void DummyDrawerB(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value);
    void DummyDrawerC(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value);

    struct CustomDrawerState
    {
        int32_t CallCount{ 0 };
        mutable std::vector<std::string> DelegatedPaths;
    };

    CustomDrawerState* g_customDrawerState{ nullptr };
    [[nodiscard]] std::optional<dd::ui::FieldDecoration> DelegatedDecoratorCallback(
        std::string_view field_path,
        const void* user_data);
    void DelegatingCustomStructDrawer(const dd::ui::DrawContext& context,
                                      const foundation::reflect::TypeInfo& type,
                                      const void* value);
}

namespace foundation::reflect
{
    template<>
    struct Describe<SmallMode>
    {
        static constexpr std::string_view Name = "SmallMode";
        static constexpr std::array<EnumCase<SmallMode>, 3> Cases
        {
            EnumCase<SmallMode>{ "Calm", SmallMode::Calm, "" },
            EnumCase<SmallMode>{ "Chop", SmallMode::Chop, "" },
            EnumCase<SmallMode>{ "Storm", SmallMode::Storm, "" },
        };
    };

    template<>
    struct Describe<LargeMode>
    {
        static constexpr std::string_view Name = "LargeMode";
        static constexpr std::array<EnumCase<LargeMode>, 5> Cases
        {
            EnumCase<LargeMode>{ "PresetA", LargeMode::PresetA, "" },
            EnumCase<LargeMode>{ "PresetB", LargeMode::PresetB, "" },
            EnumCase<LargeMode>{ "PresetC", LargeMode::PresetC, "" },
            EnumCase<LargeMode>{ "PresetD", LargeMode::PresetD, "" },
            EnumCase<LargeMode>{ "PresetE", LargeMode::PresetE, "" },
        };
    };

    template<>
    struct Describe<NestedParams>
    {
        static constexpr std::string_view Name = "NestedParams";
        static constexpr std::tuple Fields
        {
            Field{ "Value", &NestedParams::Value, FieldMetadata{} },
            Field{
                "Ratio",
                &NestedParams::Ratio,
                FieldMetadata{
                    .Range = FieldRange{ 0.0, 1.0 },
                    .Ui = FieldUiMetadata{ .Slider = FieldRange{ 0.0, 1.0 } },
                },
            },
        };
    };

    template<>
    struct Describe<VariantAltA>
    {
        static constexpr std::string_view Name = "VariantAltA";
        static constexpr std::tuple Fields
        {
            Field{ "Alpha", &VariantAltA::Alpha, FieldMetadata{} },
        };
    };

    template<>
    struct Describe<VariantAltB>
    {
        static constexpr std::string_view Name = "VariantAltB";
        static constexpr std::tuple Fields
        {
            Field{ "Tag", &VariantAltB::Tag, FieldMetadata{} },
        };
    };

    template<>
    struct Describe<TypeTaggedStruct>
    {
        static constexpr std::string_view Name = "TypeTaggedStruct";
        static constexpr std::string_view UiWidget = "TypeTag";
        static constexpr std::tuple Fields
        {
            Field{ "Score", &TypeTaggedStruct::Score, FieldMetadata{} },
        };
    };

    template<>
    struct Describe<CustomDelegatedStruct>
    {
        static constexpr std::string_view Name = "CustomDelegatedStruct";
        static constexpr std::tuple Fields
        {
            Field{ "First", &CustomDelegatedStruct::First, FieldMetadata{} },
            Field{ "Second", &CustomDelegatedStruct::Second, FieldMetadata{} },
        };
    };

    template<>
    struct Describe<InspectorScene>
    {
        static constexpr std::string_view Name = "InspectorScene";
        static constexpr std::tuple Fields
        {
            Field{ "Enabled", &InspectorScene::Enabled, FieldMetadata{} },
            Field{
                "Count",
                &InspectorScene::Count,
                FieldMetadata{
                    .Range = FieldRange{ 0.0, 100.0 },
                    .Ui = FieldUiMetadata{ .Group = "Primary" },
                },
            },
            Field{
                "Seed",
                &InspectorScene::Seed,
                FieldMetadata{ .Ui = FieldUiMetadata{ .Group = "Primary" } },
            },
            Field{
                "Speed",
                &InspectorScene::Speed,
                FieldMetadata{
                    .Unit = "m/s",
                    .Range = FieldRange{ 0.0, 50.0 },
                    .Ui = FieldUiMetadata{
                        .Label = "Wind Speed",
                        .Group = "Motion",
                        .Slider = FieldRange{ 0.0, 40.0 },
                    },
                },
            },
            Field{
                "Gain",
                &InspectorScene::Gain,
                FieldMetadata{ .Ui = FieldUiMetadata{ .Group = "Motion" } },
            },
            Field{ "Name", &InspectorScene::Name, FieldMetadata{} },
            Field{ "Mode", &InspectorScene::Mode, FieldMetadata{} },
            Field{ "Palette", &InspectorScene::Palette, FieldMetadata{} },
            Field{
                "AngleDeg",
                &InspectorScene::AngleDeg,
                FieldMetadata{ .Ui = FieldUiMetadata{ .Widget = "AngleSlider" } },
            },
            Field{
                "BlendPercent",
                &InspectorScene::BlendPercent,
                FieldMetadata{ .Ui = FieldUiMetadata{ .Widget = "Percent" } },
            },
            Field{
                "Albedo",
                &InspectorScene::Albedo,
                FieldMetadata{ .Ui = FieldUiMetadata{ .Widget = "ColorRgb" } },
            },
            Field{
                "Tint",
                &InspectorScene::Tint,
                FieldMetadata{ .Ui = FieldUiMetadata{ .Widget = "ColorRgba" } },
            },
            Field{ "LargeFixed", &InspectorScene::LargeFixed, FieldMetadata{} },
            Field{ "Items", &InspectorScene::Items, FieldMetadata{} },
            Field{ "Nested", &InspectorScene::Nested, FieldMetadata{} },
            Field{ "MaybeNested", &InspectorScene::MaybeNested, FieldMetadata{} },
            Field{ "Choice", &InspectorScene::Choice, FieldMetadata{} },
            Field{
                "TaggedStruct",
                &InspectorScene::TaggedStruct,
                FieldMetadata{ .Ui = FieldUiMetadata{ .Widget = "FieldTag" } },
            },
            Field{
                "ReadOnlyValue",
                &InspectorScene::ReadOnlyValue,
                FieldMetadata{ .ReadOnly = true },
            },
            Field{
                "HiddenValue",
                &InspectorScene::HiddenValue,
                FieldMetadata{ .Hidden = true },
            },
        };
    };
}

TEST(EditProposalTests, ToStringAndProposalBufferLifecycle)
{
    EXPECT_EQ(dd::ui::ToString(dd::ui::CommitKind::Invalid), "Invalid");
    EXPECT_EQ(dd::ui::ToString(dd::ui::CommitKind::Preview), "Preview");
    EXPECT_EQ(dd::ui::ToString(dd::ui::CommitKind::Commit), "Commit");

    EXPECT_EQ(dd::ui::ToString(dd::ui::ProposalOp::Invalid), "Invalid");
    EXPECT_EQ(dd::ui::ToString(dd::ui::ProposalOp::SetScalar), "SetScalar");
    EXPECT_EQ(dd::ui::ToString(dd::ui::ProposalOp::ResizeSequence), "ResizeSequence");
    EXPECT_EQ(dd::ui::ToString(dd::ui::ProposalOp::EmplaceOptional), "EmplaceOptional");
    EXPECT_EQ(dd::ui::ToString(dd::ui::ProposalOp::ResetOptional), "ResetOptional");
    EXPECT_EQ(dd::ui::ToString(dd::ui::ProposalOp::SetVariantIndex), "SetVariantIndex");

    dd::ui::ProposalBuffer buffer;
    EXPECT_TRUE(buffer.Empty());

    buffer.Push(dd::ui::EditProposal
    {
        .TargetId = 7u,
        .Path = "Count",
        .Op = dd::ui::ProposalOp::SetScalar,
        .Commit = dd::ui::CommitKind::Commit,
        .Value = int64_t{ 12 },
    });

    EXPECT_FALSE(buffer.Empty());
    ASSERT_EQ(buffer.Proposals().size(), 1u);
    EXPECT_EQ(buffer.Proposals()[0].Path, "Count");

    buffer.Clear();
    EXPECT_TRUE(buffer.Empty());
}

TEST(WidgetRegistryTests, ResolvePriorityAndOverride)
{
    dd::ui::WidgetRegistry registry;
    registry.RegisterBuiltins();

    registry.RegisterTypeName("TypeTaggedStruct", &DummyDrawerA);
    registry.RegisterTag("TypeTag", &DummyDrawerB);
    registry.RegisterTag("FieldTag", &DummyDrawerC);

    const foundation::reflect::TypeInfo& taggedType = foundation::reflect::GetTypeInfo<TypeTaggedStruct>();
    const foundation::reflect::FieldMetadata fieldMeta
    {
        .Ui = foundation::reflect::FieldUiMetadata{ .Widget = "FieldTag" },
    };

    // Priority 1: FieldMetadata::Ui.Widget overrides TypeInfo::UiWidget and TypeInfo::Name.
    EXPECT_EQ(registry.Resolve(taggedType, &fieldMeta), &DummyDrawerC);

    // Priority 2: TypeInfo::UiWidget overrides TypeInfo::Name when metadata has no widget tag.
    EXPECT_EQ(registry.Resolve(taggedType, nullptr), &DummyDrawerB);

    // Priority 3: TypeInfo::Name resolves when no tag matches.
    registry.RegisterTag("TypeTag", nullptr);
    EXPECT_EQ(registry.Resolve(taggedType, nullptr), &DummyDrawerA);

    // Overwriting TypeName replaces previous drawer.
    registry.RegisterTypeName("TypeTaggedStruct", &DummyDrawerC);
    EXPECT_EQ(registry.Resolve(taggedType, nullptr), &DummyDrawerC);

    // Priority 4: TypeKind fallback when neither tags nor type name match.
    registry.RegisterTypeName("TypeTaggedStruct", nullptr);
    EXPECT_EQ(registry.Resolve(taggedType, nullptr),
              registry.ResolveKindFallback(foundation::reflect::TypeKind::Struct));

    EXPECT_EQ(registry.ResolveKindFallback(foundation::reflect::TypeKind::Invalid), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Bool), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Int), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Float32), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Float64), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::String), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Enum), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Sequence), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Optional), nullptr);
    EXPECT_NE(registry.ResolveKindFallback(foundation::reflect::TypeKind::Variant), nullptr);
}

TEST(EditProposalTests, ApplyEditProposalScalarsEnumsAndRefusals)
{
    InspectorScene scene{};
    const foundation::reflect::TypeInfo& rootType = foundation::reflect::GetTypeInfo<InspectorScene>();

    EXPECT_FALSE(dd::ui::ApplyEditProposal(rootType, nullptr, dd::ui::EditProposal{}));

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Enabled", .Value = false }));
    EXPECT_FALSE(scene.Enabled);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Count", .Value = int64_t{ 42 } }));
    EXPECT_EQ(scene.Count, 42);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Seed", .Value = uint64_t{ 12345u } }));
    EXPECT_EQ(scene.Seed, 12345u);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Speed", .Value = 18.5 }));
    EXPECT_FLOAT_EQ(scene.Speed, 18.5f);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Gain", .Value = 4.75 }));
    EXPECT_DOUBLE_EQ(scene.Gain, 4.75);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Name", .Value = std::string{ "pacific" } }));
    EXPECT_EQ(scene.Name, "pacific");

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Mode", .Value = std::string{ "Storm" } }));
    EXPECT_EQ(scene.Mode, SmallMode::Storm);

    // Refusals must fail and leave target values unchanged.
    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "ReadOnlyValue", .Value = int64_t{ 1 } }));
    EXPECT_EQ(scene.ReadOnlyValue, 77);

    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Count", .Value = int64_t{ 200 } }));
    EXPECT_EQ(scene.Count, 42);

    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Mode", .Value = std::string{ "Nonexistent" } }));
    EXPECT_EQ(scene.Mode, SmallMode::Storm);

    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "NoSuchField", .Value = int64_t{ 0 } }));
}

TEST(EditProposalTests, ApplyEditProposalSequenceOptionalAndVariantOps)
{
    InspectorScene scene{};
    const foundation::reflect::TypeInfo& rootType = foundation::reflect::GetTypeInfo<InspectorScene>();

    // ResizeSequence grow and shrink on std::vector, reject negative count and fixed std::array.
    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Items", .Op = dd::ui::ProposalOp::ResizeSequence, .IntArgument = 4 }));
    EXPECT_EQ(scene.Items.size(), 4u);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Items", .Op = dd::ui::ProposalOp::ResizeSequence, .IntArgument = 1 }));
    EXPECT_EQ(scene.Items.size(), 1u);

    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{
            .Path = "Items",
            .Op = dd::ui::ProposalOp::ResizeSequence,
            .IntArgument = -1,
        }));
    EXPECT_EQ(scene.Items.size(), 1u);

    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{
            .Path = "Albedo",
            .Op = dd::ui::ProposalOp::ResizeSequence,
            .IntArgument = 2,
        }));
    EXPECT_EQ(scene.Albedo.size(), 3u);

    // Optional: scalar write fails while empty, succeeds after EmplaceOptional, cleared by ResetOptional.
    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "MaybeNested.Value", .Value = int64_t{ 55 } }));

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "MaybeNested", .Op = dd::ui::ProposalOp::EmplaceOptional }));
    ASSERT_TRUE(scene.MaybeNested.has_value());

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "MaybeNested.Value", .Value = int64_t{ 55 } }));
    EXPECT_EQ(scene.MaybeNested->Value, 55);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "MaybeNested", .Op = dd::ui::ProposalOp::ResetOptional }));
    EXPECT_FALSE(scene.MaybeNested.has_value());

    // Variant: out-of-range rejected, SetVariantIndex switches alternative, then nested write succeeds.
    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{
            .Path = "Choice",
            .Op = dd::ui::ProposalOp::SetVariantIndex,
            .IntArgument = 2,
        }));
    EXPECT_FALSE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{
            .Path = "Choice",
            .Op = dd::ui::ProposalOp::SetVariantIndex,
            .IntArgument = -1,
        }));
    EXPECT_EQ(scene.Choice.index(), 0u);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{
            .Path = "Choice",
            .Op = dd::ui::ProposalOp::SetVariantIndex,
            .IntArgument = 1,
        }));
    ASSERT_EQ(scene.Choice.index(), 1u);

    EXPECT_TRUE(dd::ui::ApplyEditProposal(
        rootType,
        &scene,
        dd::ui::EditProposal{ .Path = "Choice.Tag", .Value = std::string{ "updated" } }));
    EXPECT_EQ(std::get<VariantAltB>(scene.Choice).Tag, "updated");
}

TEST(InspectorTests, HeadlessDrawAllKindsDecoratorPathsAndStackBalance)
{
    HeadlessImGuiFrame frame;
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    dd::ui::ApplyImGuiTheme(theme);

    dd::ui::WidgetRegistry registry;
    registry.RegisterBuiltins();
    const dd::ui::Inspector inspector(registry);

    InspectorScene scene{};
    scene.MaybeNested = NestedParams{ .Value = 33, .Ratio = 0.25f };
    dd::ui::ProposalBuffer proposals;
    DecoratorCapture capture;
    const dd::ui::FieldDecorator decorator{ &CaptureDecoratorCallback, &capture };

    frame.BeginWindow("InspectorTest", 720.0f, 960.0f);
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const int32_t initialItemWidthDepth = window->DC.ItemWidthStack.Size;
    const int32_t initialIdStackDepth = window->IDStack.Size;

    inspector.Draw(101u, "SCENE", scene, proposals, decorator);

    EXPECT_EQ(window->DC.ItemWidthStack.Size, initialItemWidthDepth);
    EXPECT_EQ(window->IDStack.Size, initialIdStackDepth);
    EXPECT_TRUE(proposals.Empty());

    const auto hasPath = [&](std::string_view expected)
    {
        return std::ranges::find(capture.VisitedPaths, expected) != capture.VisitedPaths.end();
    };

    EXPECT_TRUE(hasPath("Enabled"));
    EXPECT_TRUE(hasPath("Count"));
    EXPECT_TRUE(hasPath("Speed"));
    EXPECT_TRUE(hasPath("Palette"));
    EXPECT_TRUE(hasPath("Albedo"));
    EXPECT_TRUE(hasPath("Items[0]"));
    EXPECT_TRUE(hasPath("Items[1]"));
    EXPECT_TRUE(hasPath("Nested.Value"));
    EXPECT_TRUE(hasPath("Nested.Ratio"));
    EXPECT_TRUE(hasPath("MaybeNested.Value"));
    EXPECT_TRUE(hasPath("MaybeNested.Ratio"));
    EXPECT_TRUE(hasPath("Choice.Alpha"));
    EXPECT_TRUE(hasPath("TaggedStruct.Score"));
    EXPECT_TRUE(hasPath("ReadOnlyValue"));
    EXPECT_FALSE(hasPath("HiddenValue"));

    frame.EndFrameAndRender();
}

TEST(InspectorTests, CustomStructDrawerDelegatesToDrawDefaultFields)
{
    HeadlessImGuiFrame frame;
    const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
    dd::ui::ApplyImGuiTheme(theme);

    CustomDrawerState state{};
    g_customDrawerState = &state;

    dd::ui::WidgetRegistry registry;
    registry.RegisterBuiltins();
    registry.RegisterTypeName("CustomDelegatedStruct", &DelegatingCustomStructDrawer);

    const dd::ui::Inspector inspector(registry);
    const CustomDelegatedStruct target{};
    dd::ui::ProposalBuffer proposals;

    frame.BeginWindow("CustomStructTest", 640.0f, 480.0f);
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const int32_t initialItemWidthDepth = window->DC.ItemWidthStack.Size;
    const int32_t initialIdStackDepth = window->IDStack.Size;

    inspector.Draw(55u, "CUSTOM", target, proposals, dd::ui::k_NoDecorator);

    EXPECT_EQ(window->DC.ItemWidthStack.Size, initialItemWidthDepth);
    EXPECT_EQ(window->IDStack.Size, initialIdStackDepth);
    EXPECT_EQ(state.CallCount, 1);
    ASSERT_EQ(state.DelegatedPaths.size(), 2u);
    EXPECT_EQ(state.DelegatedPaths[0], "First");
    EXPECT_EQ(state.DelegatedPaths[1], "Second");

    g_customDrawerState = nullptr;
    frame.EndFrameAndRender();
}

namespace
{
    std::optional<dd::ui::FieldDecoration> CaptureDecoratorCallback(std::string_view field_path,
                                                                    const void* user_data)
    {
        const auto* capture = static_cast<const DecoratorCapture*>(user_data);
        capture->VisitedPaths.emplace_back(field_path);

        if (field_path == "Speed")
        {
            return dd::ui::FieldDecoration{ .SecondaryText = "Knots", .HintText = "Ocean surface wind" };
        }

        return std::nullopt;
    }

    void DummyDrawerA(const dd::ui::DrawContext& /*context*/,
                      const foundation::reflect::TypeInfo& /*type*/,
                      const void* /*value*/)
    {}

    void DummyDrawerB(const dd::ui::DrawContext& /*context*/,
                      const foundation::reflect::TypeInfo& /*type*/,
                      const void* /*value*/)
    {}

    void DummyDrawerC(const dd::ui::DrawContext& /*context*/,
                      const foundation::reflect::TypeInfo& /*type*/,
                      const void* /*value*/)
    {}

    std::optional<dd::ui::FieldDecoration> DelegatedDecoratorCallback(std::string_view field_path,
                                                                      const void* user_data)
    {
        const auto* state = static_cast<const CustomDrawerState*>(user_data);
        state->DelegatedPaths.emplace_back(field_path);
        return dd::ui::FieldDecoration{ .SecondaryText = "Delegated", .HintText = "" };
    }

    void DelegatingCustomStructDrawer(const dd::ui::DrawContext& context,
                                      const foundation::reflect::TypeInfo& type,
                                      const void* value)
    {
        if (g_customDrawerState != nullptr)
        {
            ++g_customDrawerState->CallCount;
        }

        const dd::ui::FieldDecorator innerDecorator{ &DelegatedDecoratorCallback, g_customDrawerState };
        context.DrawDefaultFields(type, value, innerDecorator);
    }
}

namespace
{
    struct GroupedTarget
    {
        float Deep{ 1.0f };
        float First{ 2.0f };
        float Skipped{ 3.0f };
        float Second{ 4.0f };
        float Loose{ 5.0f };
    };

    // a control that shows First doubled
    class DoubleFirstRemap final : public dd::ui::Remap
    {
    public:
        [[nodiscard]] std::string_view Name() const noexcept final
        {
            return "test.DoubleFirst";
        }

        [[nodiscard]] dd::ui::RemapControl Control() const noexcept final
        {
            return dd::ui::RemapControl{ .Label = "Double first", .Doc = {}, .Unit = {}, .Format = "%.2f", .Tint = {},
                                         .Min = 0.0, .Max = 10.0 };
        }

        [[nodiscard]] double Read(const void* object) const noexcept final
        {
            return 2.0 * static_cast<double>(static_cast<const GroupedTarget*>(object)->First);
        }

        [[nodiscard]] int32_t Write(double control_value,
                                    const void* /*object*/,
                                    std::span<dd::ui::RemapWrite> writes) const noexcept final
        {
            writes[0] = dd::ui::RemapWrite{ "First", 0.5 * control_value };
            return 1;
        }
    };
}

template<>
struct foundation::reflect::Describe<GroupedTarget>
{
    static constexpr std::string_view Name = "GroupedTarget";
    static constexpr std::tuple Fields
    {
        Field<GroupedTarget, float>{ "Deep", &GroupedTarget::Deep,
                                     FieldMetadata{ .Ui = FieldUiMetadata{ .Group = "Deep", .Folded = true } } },
        Field<GroupedTarget, float>{ "First", &GroupedTarget::First,
                                     FieldMetadata{ .Ui = FieldUiMetadata{ .Group = "Top" } } },
        Field<GroupedTarget, float>{ "Skipped", &GroupedTarget::Skipped,
                                     FieldMetadata{ .Ui = FieldUiMetadata{ .Group = "Top", .NotInInspector = true } } },
        Field<GroupedTarget, float>{ "Second", &GroupedTarget::Second,
                                     FieldMetadata{ .Ui = FieldUiMetadata{ .Group = "Top" } } },
        Field<GroupedTarget, float>{ "Loose", &GroupedTarget::Loose, FieldMetadata{} },
    };
};

TEST(InspectorTests, GroupsFoldsRemapsAndSkippedFields)
{
    const DoubleFirstRemap remap{};
    dd::ui::WidgetRegistry registry;
    registry.RegisterBuiltins();
    registry.Remaps().Register("GroupedTarget", "First", remap);
    const dd::ui::Inspector inspector(registry);
    const GroupedTarget target{};
    constexpr uint64_t k_TargetId = 9u;

    const auto drawOnce = [&](bool open_the_fold)
    {
        HeadlessImGuiFrame frame;
        const dd::ui::UiTheme theme = dd::ui::MakeEditorTheme();
        dd::ui::ApplyImGuiTheme(theme);
        frame.BeginWindow("GroupedTest", 640.0f, 640.0f);

        if (open_the_fold)
        {
            // the fold keeps its state under the root id, the group name and its caps label
            ImGui::PushID(static_cast<int>(k_TargetId ^ (k_TargetId >> 32)));
            ImGui::PushID("Deep");
            ImGui::PushID("DEEP");
            const ImGuiID stateId = ImGui::GetID("##fold_state");
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
            ImGui::GetStateStorage()->SetBool(stateId, true);
        }

        DecoratorCapture capture;
        dd::ui::ProposalBuffer proposals;
        inspector.Draw(k_TargetId, "", target, proposals, dd::ui::FieldDecorator{ &CaptureDecoratorCallback, &capture });
        EXPECT_TRUE(proposals.Empty());
        frame.EndFrameAndRender();
        return capture.VisitedPaths;
    };

    // the fold starts closed; the open group draws first, the remap right after its field, the skipped field never
    const std::vector<std::string> closed = drawOnce(false);
    const std::vector<std::string> expectedClosed{ "First", "test.DoubleFirst", "Second", "Loose" };
    EXPECT_EQ(closed, expectedClosed);

    // open, the fold draws after the open groups although its field comes first in the descriptor
    const std::vector<std::string> opened = drawOnce(true);
    const std::vector<std::string> expectedOpen{ "First", "test.DoubleFirst", "Second", "Loose", "Deep" };
    EXPECT_EQ(opened, expectedOpen);
}

TEST(RemapTests, ProposeRemapPrefixesThePathAndKeepsTheCommit)
{
    const DoubleFirstRemap remap{};
    dd::ui::RemapRegistry remaps;
    remaps.Register("GroupedTarget", "First", remap);
    // a second registration of the same remap replaces the first
    remaps.Register("GroupedTarget", "Second", remap);
    ASSERT_EQ(remaps.Count(), 1);
    EXPECT_EQ(remaps.Entries()[0].AfterField, "Second");
    EXPECT_EQ(remaps.Find("test.DoubleFirst"), &remap);
    EXPECT_EQ(remaps.Find("test.Missing"), nullptr);

    const GroupedTarget target{};
    dd::ui::ProposalBuffer proposals;
    EXPECT_EQ(dd::ui::ProposeRemap(remap, 6.0, &target, "Inner", 4u, dd::ui::CommitKind::Commit, proposals), 1);
    ASSERT_EQ(proposals.Proposals().size(), 1u);
    const dd::ui::EditProposal& proposal = proposals.Proposals()[0];
    EXPECT_EQ(proposal.Path, "Inner.First");
    EXPECT_EQ(proposal.TargetId, 4u);
    EXPECT_EQ(proposal.Commit, dd::ui::CommitKind::Commit);
    EXPECT_DOUBLE_EQ(std::get<double>(proposal.Value), 3.0);
}
